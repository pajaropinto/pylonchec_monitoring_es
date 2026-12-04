#include "json.hpp"
#include "auth.hpp"
#include "version.hpp"
#include <arpa/inet.h>
#include <chrono>
#include <algorithm>
#include <mutex>
#include <atomic>
#include <csignal>
#include <map>
#include <climits>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <netinet/in.h>
#include <sstream>
#include <string>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <thread>
#include <unistd.h>
#include <vector>


// === SERVIDOR WEB (Mongoose v7+) ===
#define MG_ENABLE_SOCKET 1
#define MG_ENABLE_DIRLIST 0
#define MG_ENABLE_HTTP_WEBSOCKET 0
#define MG_ENABLE_MQTT 0
#define MG_ENABLE_CUSTOM_IO 0
#include "mongoose.h"

using json = nlohmann::json;
using namespace std;
namespace fs = std::filesystem;


struct AppConfig {
  int num_batteries = 15;
  int delay_between_batteries = 2000;
  int delay_between_cycle_battery = 5;
  string battery_tcp_ip = "10.0.0.234";
  int battery_tcp_port = 10034;
  string mqtt_broker_ip = "10.0.0.250";
  int mqtt_broker_port = 1883;
  string mqtt_topic_base = "homeassistant/pylon";
  bool mqtt_discovery = true;
  string mqtt_discovery_prefix = "homeassistant";
  bool mqtt_discovery_celdas = false;
  double soc_alarm_threshold = 5.0;   // puntos de SOC respecto a la media
  int cycles_interval_hours = 12;     // cada cuántas horas se leen los ciclos
  int comm_alarm_failures = 3;        // fallos seguidos para dar alarma de comunicación
  int cell_imbalance_mv = 50;         // alarma si celda más alta - más baja supera esto (mV)
  int cells_per_cycle = 2;            // lecturas "bat N" (detalle de celdas) por ciclo rápido
  int mqtt_publish_interval_s = 30;   // cada cuánto se publican los totales en MQTT
  string mqtt_user = "";
  string mqtt_password = "";
};
AppConfig g_config;
// g_config solo lo escribe el hilo principal; los demás hilos leen una copia
// protegida con este mutex (cfg_snapshot()).
static std::mutex g_cfg_mx;
static AppConfig cfg_snapshot() {
  std::lock_guard<std::mutex> lk(g_cfg_mx);
  return g_config;
}

static std::mutex g_log_mx;
void log_message(const string &msg) {
  std::lock_guard<std::mutex> lk(g_log_mx);
  cout << msg << endl;
}

// Escritura atómica: fichero temporal + rename (un corte no deja el fichero a medias)
static bool write_file_atomic(const string &path, const string &content) {
  string tmp = path + ".tmp";
  {
    ofstream f(tmp, ios::trunc);
    if (!f) return false;
    f << content;
    f.flush();
    if (!f) return false;
  }
  std::error_code ec;
  fs::rename(tmp, path, ec);
  return !ec;
}

// Un topic MQTT de configuración: sin comodines, sin espacios, sin / al
// principio/final ni //, hasta 100 caracteres.
static bool valid_topic(const string &t) {
  if (t.empty() || t.size() > 100) return false;
  if (t.front() == '/' || t.back() == '/') return false;
  if (t.find("//") != string::npos) return false;
  for (unsigned char c : t)
    if (c <= 32 || c == '#' || c == '+' || c == 127) return false;
  return true;
}

void load_config(bool verbose = true) {
  try {
    if (!fs::exists("config/app_config.json")) {
      log_message(
          "⚠️ config/app_config.json no existe. Creando predeterminado.");
      json default_cfg = {{"num_batteries", 15},
                          {"delay_between_batteries", 2000},
                          {"delay_between_cycle_battery", 5},
                          {"battery_tcp_ip", "10.0.0.234"},
                          {"battery_tcp_port", 10034},
                          {"mqtt_broker_ip", "10.0.0.250"},
                          {"mqtt_broker_port", 1883},
                          {"mqtt_topic_base", "homeassistant/pylon"},
                          {"mqtt_discovery", true},
                          {"mqtt_discovery_prefix", "homeassistant"},
                          {"mqtt_discovery_celdas", false},
                          {"soc_alarm_threshold", 5.0},
                          {"cycles_interval_hours", 12},
                          {"comm_alarm_failures", 3},
                          {"cell_imbalance_mv", 50},
                          {"cells_per_cycle", 2},
                          {"mqtt_publish_interval_s", 30},
                          {"mqtt_user", ""},
                          {"mqtt_password", ""}};
      fs::create_directories("config");
      write_file_atomic("config/app_config.json", default_cfg.dump(4) + "\n");
    }

    ifstream f("config/app_config.json");
    json j;
    f >> j;

    AppConfig c = g_config;
    c.num_batteries = std::clamp(j.value("num_batteries", 15), 1, 16);
    c.delay_between_batteries =
        std::max(100, j.value("delay_between_batteries", 2000));
    c.delay_between_cycle_battery =
        std::max(1, j.value("delay_between_cycle_battery", 5));
    c.battery_tcp_ip = j.value("battery_tcp_ip", "10.0.0.234");
    c.battery_tcp_port = j.value("battery_tcp_port", 10034);
    c.mqtt_broker_ip = j.value("mqtt_broker_ip", "10.0.0.250");
    c.mqtt_broker_port = j.value("mqtt_broker_port", 1883);
    c.mqtt_topic_base = j.value("mqtt_topic_base", "homeassistant/pylon");
    if (!valid_topic(c.mqtt_topic_base)) {
      log_message("⚠️ mqtt_topic_base no válido; se usa homeassistant/pylon");
      c.mqtt_topic_base = "homeassistant/pylon";
    }
    c.mqtt_discovery = j.value("mqtt_discovery", true);
    c.mqtt_discovery_prefix = j.value("mqtt_discovery_prefix", "homeassistant");
    if (!valid_topic(c.mqtt_discovery_prefix)) {
      log_message("⚠️ mqtt_discovery_prefix no válido; se usa homeassistant");
      c.mqtt_discovery_prefix = "homeassistant";
    }
    c.mqtt_discovery_celdas = j.value("mqtt_discovery_celdas", false);
    c.soc_alarm_threshold =
        std::clamp(j.value("soc_alarm_threshold", 5.0), 0.0, 100.0);
    c.cycles_interval_hours =
        std::clamp(j.value("cycles_interval_hours", 12), 1, 168);
    c.comm_alarm_failures =
        std::clamp(j.value("comm_alarm_failures", 3), 1, 20);
    c.cell_imbalance_mv = std::clamp(j.value("cell_imbalance_mv", 50), 10, 1000);
    c.cells_per_cycle = std::clamp(j.value("cells_per_cycle", 2), 1, 16);
    c.mqtt_publish_interval_s = std::clamp(j.value("mqtt_publish_interval_s", 30), 5, 600);
    c.mqtt_user = j.value("mqtt_user", "");
    c.mqtt_password = j.value("mqtt_password", "");

    {
      std::lock_guard<std::mutex> lk(g_cfg_mx);
      g_config = c;
    }

    if (verbose) {
      log_message("✅ Configuración cargada:");
      log_message("   num_batteries: " + to_string(g_config.num_batteries));
      log_message("   delay_between_batteries: " +
                  to_string(g_config.delay_between_batteries) + " ms");
      log_message("   delay_between_cycle_battery: " +
                  to_string(g_config.delay_between_cycle_battery) + " min");
    }
  } catch (const exception &e) {
    log_message("❌ Error al cargar config: " + string(e.what()));
  }
}

// === DATOS EN VIVO PARA LA WEB ===
// La web recibe los datos directamente de la aplicación (GET /api/data); no
// necesita conectarse al broker MQTT.
static std::mutex g_live_mx;
static json g_live = {{"system", nullptr},
                      {"batteries", nullptr},
                      {"ciclos", {{"estado", "pendiente"}, {"pendientes", json::array()},
                                  {"ultima_lectura", 0}, {"maximo", nullptr},
                                  {"verificadas", 0}, {"total", 0},
                                  {"valores", json::object()}, {"intervalo_horas", 12}}},
                      {"raw", json::object()},
                      {"cell_alarms", json::object()},
                      {"updated", 0}};
static void live_set(const string &key, const json &value) {
  std::lock_guard<std::mutex> lk(g_live_mx);
  g_live[key] = value;
  g_live["updated"] = (long long)time(nullptr);
}
static void live_set_bat(const string &key, const string &bat, const json &value) {
  std::lock_guard<std::mutex> lk(g_live_mx);
  g_live[key][bat] = value;
  g_live["updated"] = (long long)time(nullptr);
}
static json live_get(int num_batteries) {
  std::lock_guard<std::mutex> lk(g_live_mx);
  json j = g_live;
  j["num_batteries"] = num_batteries;
  j["now"] = (long long)time(nullptr);
  return j;
}

// El hilo web lee siempre el fichero (g_config lo modifica el hilo principal)
static json read_config_file() {
  try {
    ifstream f("config/app_config.json");
    json j;
    f >> j;
    return j;
  } catch (...) {
    return json::object();
  }
}

// === VALIDACIÓN DE LA CONFIGURACIÓN ===
// Devuelve "" si es válida o el mensaje de error.
static string validate_config(const json &j) {
  auto num_in = [&](const char *k, int lo, int hi) -> string {
    if (!j.contains(k)) return string("Falta el campo ") + k;
    if (!j[k].is_number_integer()) return string(k) + " debe ser un número entero";
    int v = j[k].get<int>();
    if (v < lo || v > hi)
      return string(k) + " debe estar entre " + to_string(lo) + " y " + to_string(hi);
    return "";
  };
  struct { const char *k; int lo, hi; } nums[] = {
      {"num_batteries", 1, 16},        {"delay_between_batteries", 100, 60000},
      {"delay_between_cycle_battery", 1, 1440}, {"battery_tcp_port", 1, 65535},
      {"mqtt_broker_port", 1, 65535}};
  for (auto &n : nums) {
    string e = num_in(n.k, n.lo, n.hi);
    if (!e.empty()) return e;
  }
  for (const char *k : {"battery_tcp_ip", "mqtt_broker_ip"}) {
    if (!j.contains(k) || !j[k].is_string()) return string("Falta el campo ") + k;
    struct in_addr a;
    if (inet_pton(AF_INET, j[k].get<string>().c_str(), &a) != 1)
      return string(k) + " debe ser una dirección IPv4 válida";
  }
  for (const char *k : {"mqtt_topic_base", "mqtt_discovery_prefix"}) {
    if (j.contains(k) && (!j[k].is_string() || !valid_topic(j[k].get<string>())))
      return string(k) + " no es un topic válido (sin # ni +, sin espacios, sin / al principio o al final)";
  }
  if (j.contains("soc_alarm_threshold")) {
    if (!j["soc_alarm_threshold"].is_number()) return "soc_alarm_threshold debe ser un número";
    double v = j["soc_alarm_threshold"].get<double>();
    if (v < 0 || v > 100) return "soc_alarm_threshold debe estar entre 0 y 100";
  }
  if (j.contains("cycles_interval_hours")) {
    if (!j["cycles_interval_hours"].is_number_integer()) return "cycles_interval_hours debe ser un número entero";
    int v = j["cycles_interval_hours"].get<int>();
    if (v < 1 || v > 168) return "cycles_interval_hours debe estar entre 1 y 168";
  }
  if (j.contains("comm_alarm_failures")) {
    if (!j["comm_alarm_failures"].is_number_integer()) return "comm_alarm_failures debe ser un número entero";
    int v = j["comm_alarm_failures"].get<int>();
    if (v < 1 || v > 20) return "comm_alarm_failures debe estar entre 1 y 20";
  }
  struct { const char *k; int lo, hi; } opt[] = {
      {"cell_imbalance_mv", 10, 1000}, {"cells_per_cycle", 1, 16},
      {"mqtt_publish_interval_s", 5, 600}};
  for (auto &o : opt) {
    if (!j.contains(o.k)) continue;
    string e = num_in(o.k, o.lo, o.hi);
    if (!e.empty()) return e;
  }
  for (const char *k : {"mqtt_discovery", "mqtt_discovery_celdas"}) {
    if (j.contains(k) && !j[k].is_boolean()) return string(k) + " debe ser verdadero/falso";
  }
  if (j.contains("mqtt_user") && !j["mqtt_user"].is_string())
    return "mqtt_user debe ser texto";
  return "";
}

// Vigilancia del servicio: última vuelta del ciclo de lectura (ver main)
static std::atomic<long long> g_last_loop{0};
static std::atomic<long long> g_last_pwr_ok{0};
static const int STALE_S = 300;

// === AUTENTICACIÓN / RUTAS ===
static string get_cookie(struct mg_http_message *hm, const string &name) {
  struct mg_str *h = mg_http_get_header(hm, "Cookie");
  if (!h) return "";
  string all(h->buf, h->len);
  size_t pos = 0;
  while (pos < all.size()) {
    size_t end = all.find(';', pos);
    if (end == string::npos) end = all.size();
    string part = all.substr(pos, end - pos);
    size_t b = part.find_first_not_of(' ');
    if (b != string::npos) part = part.substr(b);
    if (part.compare(0, name.size() + 1, name + "=") == 0)
      return part.substr(name.size() + 1);
    pos = end + 1;
  }
  return "";
}

static void reply_json(struct mg_connection *c, int code, const json &j,
                       const string &extra_headers = "") {
  string headers = "Content-Type: application/json\r\n" + extra_headers;
  string body = j.dump();
  mg_http_reply(c, code, headers.c_str(), "%s", body.c_str());
}

static void reply_err(struct mg_connection *c, int code, const string &msg) {
  reply_json(c, code, {{"error", msg}});
}

static bool ends_with(const string &s, const string &suf) {
  return s.size() >= suf.size() &&
         s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

// === MANEJADOR DE EVENTOS HTTP ===
static void fn(struct mg_connection *c, int ev, void *ev_data) {
  if (ev != MG_EV_HTTP_MSG)
    return;
  struct mg_http_message *hm = (struct mg_http_message *)ev_data;
  string uri(hm->uri.buf, hm->uri.len);
  string method(hm->method.buf, hm->method.len);
  string body(hm->body.buf, hm->body.len);

  // --- Login (única ruta de API sin sesión) ---
  if (uri == "/api/login" && method == "POST") {
    try {
      json j = json::parse(body);
      string user = j.value("username", "");
      string pass = j.value("password", "");
      string token;
      int code = 401;
      string err = auth::login(user, pass, token, code);
      if (!err.empty()) {
        log_message("🔒 Login fallido: " + user.substr(0, 32));
        reply_err(c, code, err);
        return;
      }
      auth::User u;
      auth::get_user(user, &u);
      log_message("🔓 Login: " + user);
      reply_json(c, 200, {{"status", "OK"}, {"username", u.name}, {"role", u.role}},
                 "Set-Cookie: session=" + token +
                     "; Path=/; HttpOnly; SameSite=Strict; Max-Age=" +
                     to_string(auth::SESSION_SECONDS) + "\r\n");
    } catch (...) {
      reply_err(c, 400, "Petición no válida");
    }
    return;
  }

  // --- Salud del servicio (pública; la usa el HEALTHCHECK de Docker) ---
  if (uri == "/api/health") {
    long long age = time(nullptr) - g_last_loop.load();
    bool ok = age < STALE_S;
    reply_json(c, ok ? 200 : 503,
               {{"estado", ok ? "ok" : "sin ciclos de lectura"},
                {"segundos_desde_ultimo_ciclo", age},
                {"ultima_lectura_pwr_correcta", g_last_pwr_ok.load()},
                {"version", APP_VERSION}});
    return;
  }

  // --- Ficheros de la pantalla de acceso (públicos) ---
  bool is_public_file =
      (uri == "/login.html" || uri == "/login.js" || uri == "/style.css");

  string token = get_cookie(hm, "session");
  string who = auth::session_user(token);
  auth::User me;
  bool logged = !who.empty() && auth::get_user(who, &me);

  if (!logged && !is_public_file) {
    if (uri == "/" || ends_with(uri, ".html")) {
      mg_http_reply(c, 302, "Location: /login.html\r\n", "");
    } else {
      reply_err(c, 401, "No autenticado");
    }
    return;
  }

  if (logged) {
    bool is_admin = (me.role == "admin");

    if (uri == "/api/logout" && method == "POST") {
      auth::logout(token);
      reply_json(c, 200, {{"status", "OK"}},
                 "Set-Cookie: session=; Path=/; HttpOnly; Max-Age=0\r\n");
      return;
    }
    if (uri == "/api/me" && method == "GET") {
      reply_json(c, 200,
                 {{"username", me.name},
                  {"role", me.role},
                  {"version", APP_VERSION},
                  {"default_password", is_admin && me.name == "admin" &&
                                           auth::default_admin_password()}});
      return;
    }
    // Datos en vivo para la web (cualquier usuario con sesión)
    if (uri == "/api/data" && method == "GET") {
      reply_json(c, 200, live_get(read_config_file().value("num_batteries", 15)));
      return;
    }
    if (uri == "/api/password" && method == "POST") {
      try {
        json j = json::parse(body);
        string err = auth::change_own_password(
            me.name, j.value("old_password", ""), j.value("new_password", ""));
        if (!err.empty()) { reply_err(c, 400, err); return; }
        reply_json(c, 200, {{"status", "OK"}});
      } catch (...) {
        reply_err(c, 400, "Petición no válida");
      }
      return;
    }

    // --- Solo administradores ---
    if (uri.rfind("/api/users", 0) == 0 || uri == "/api/config") {
      if (!is_admin) { reply_err(c, 403, "Se necesita categoría admin"); return; }

      if (uri == "/api/users" && method == "GET") {
        reply_json(c, 200, auth::list_users());
        return;
      }
      if (uri == "/api/users" && method == "POST") {
        try {
          json j = json::parse(body);
          string name = j.value("username", "");
          string err = auth::upsert_user(name, j.value("role", "user"),
                                         j.value("password", ""));
          if (!err.empty()) { reply_err(c, 400, err); return; }
          // Si cambia la categoría o la contraseña, se cierran sus sesiones
          if (name != me.name) auth::drop_sessions_of(name);
          log_message("👤 Usuario guardado: " + name + " por " + me.name);
          reply_json(c, 200, {{"status", "OK"}});
        } catch (...) {
          reply_err(c, 400, "Petición no válida");
        }
        return;
      }
      if (uri == "/api/users/delete" && method == "POST") {
        try {
          json j = json::parse(body);
          string name = j.value("username", "");
          string err = auth::delete_user(name);
          if (!err.empty()) { reply_err(c, 400, err); return; }
          auth::drop_sessions_of(name);
          log_message("👤 Usuario eliminado: " + name + " por " + me.name);
          reply_json(c, 200, {{"status", "OK"}});
        } catch (...) {
          reply_err(c, 400, "Petición no válida");
        }
        return;
      }

      if (uri == "/api/config" && method == "GET") {
        ifstream f("config/app_config.json");
        if (!f.is_open()) { reply_err(c, 500, "Config file not found"); return; }
        json j;
        try {
          f >> j;
          // Nunca se devuelve la contraseña MQTT al navegador
          bool pw_set = j.contains("mqtt_password") &&
                        j["mqtt_password"].is_string() &&
                        !j["mqtt_password"].get<string>().empty();
          j.erase("mqtt_password");
          j["mqtt_password_set"] = pw_set;
          // Valores por defecto de los campos que falten en un fichero antiguo
          json defaults = {{"mqtt_topic_base", "homeassistant/pylon"},
                           {"mqtt_discovery", true},
                           {"mqtt_discovery_prefix", "homeassistant"},
                           {"mqtt_discovery_celdas", false},
                           {"soc_alarm_threshold", 5.0},
                           {"cycles_interval_hours", 12},
                           {"comm_alarm_failures", 3},
                           {"cell_imbalance_mv", 50},
                           {"cells_per_cycle", 2},
                           {"mqtt_publish_interval_s", 30}};
          for (auto it = defaults.begin(); it != defaults.end(); ++it)
            if (!j.contains(it.key())) j[it.key()] = it.value();
          reply_json(c, 200, j);
        } catch (...) {
          reply_err(c, 500, "Invalid config");
        }
        return;
      }
      if (uri == "/api/config" && method == "POST") {
        try {
          json j = json::parse(body);
          string err = validate_config(j);
          if (!err.empty()) { reply_err(c, 400, err); return; }
          j.erase("mqtt_password_set");
          // Contraseña vacía o ausente = conservar la actual
          if (!j.contains("mqtt_password") || !j["mqtt_password"].is_string() ||
              j["mqtt_password"].get<string>().empty()) {
            j["mqtt_password"] = read_config_file().value("mqtt_password", "");
          }
          if (!write_file_atomic("config/app_config.json", j.dump(4) + "\n")) {
            reply_err(c, 500, "No se pudo guardar la configuración");
            return;
          }
          log_message("⚙️ Configuración guardada por " + me.name);
          reply_json(c, 200, {{"status", "OK"}});
        } catch (...) {
          reply_err(c, 400, "Invalid JSON");
        }
        return;
      }
    }
  }

  // --- Ficheros estáticos ---
  if (uri.rfind("/api/", 0) == 0) {
    reply_err(c, 404, "Not found");
    return;
  }
  string filepath = "www" + uri;
  if (uri == "/")
    filepath = "www/index.html";

  // Prevenir directory traversal
  if (filepath.find("..") != string::npos) {
    reply_err(c, 403, "Forbidden");
    return;
  }
  if (!fs::exists(filepath) || fs::is_directory(filepath)) {
    reply_err(c, 404, "Not found");
    return;
  }
  mg_http_serve_opts opts{};
  mg_http_serve_file(c, hm, filepath.c_str(), &opts);
}

// === CONEXIÓN TCP CON LÍMITE DE TIEMPO (consola y MQTT) ===
static int tcp_connect(const string &ip, int port, int timeout_s) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) <= 0) {
    close(fd);
    return -1;
  }
  int flags = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  int res = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
  if (res < 0) {
    if (errno != EINPROGRESS) {
      close(fd);
      return -1;
    }
    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(fd, &wfds);
    struct timeval tv = {timeout_s, 0};
    if (select(fd + 1, nullptr, &wfds, nullptr, &tv) <= 0) {
      close(fd);
      return -1;
    }
    int so_error = 0;
    socklen_t len = sizeof(so_error);
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &len);
    if (so_error != 0) {
      close(fd);
      return -1;
    }
  }
  fcntl(fd, F_SETFL, flags);
  struct timeval io_to = {timeout_s, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &io_to, sizeof(io_to));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &io_to, sizeof(io_to));
  return fd;
}

// === CONSOLA DE LAS BATERÍAS ===
// El conversor TCP/serie reenvía TODA la salida de la consola a cualquier
// cliente conectado, así que una respuesta puede traer restos de otra orden.
// Por eso la respuesta válida es solo el texto que va desde el ECO de nuestra
// orden ("bat 3" / "pylon>bat 3") hasta "Command completed successfully".
// Se deja de leer en cuanto llega esa marca (sin esperar silencios) y nunca
// más de timeout_ms ni de 256 KB.
static const char *CONSOLE_END = "Command completed successfully";

// Posición justo después del ÚLTIMO eco de la orden (orden completa seguida de
// fin de línea, al principio de línea o tras el prompt "pylon>").
static bool find_echo(const string &buf, const string &cmd, size_t &after) {
  size_t p = 0, found = string::npos;
  while ((p = buf.find(cmd, p)) != string::npos) {
    size_t e = p + cmd.size();
    bool start_ok = p == 0 || buf[p - 1] == '\n' || buf[p - 1] == '\r' || buf[p - 1] == '>';
    if (start_ok && e < buf.size() && (buf[e] == '\r' || buf[e] == '\n')) found = e;
    p = e;
  }
  if (found == string::npos) return false;
  after = found;
  return true;
}

// Extrae del texto recibido la respuesta a "cmd" (o "" si no está completa).
static string extract_reply(const string &buf, const string &cmd) {
  size_t after;
  if (!find_echo(buf, cmd, after)) return "";
  size_t end = buf.find(CONSOLE_END, after);
  if (end == string::npos) return "";
  return buf.substr(after, end - after);
}

// Devuelve la respuesta (sin eco ni marca final) o "" si no llegó completa.
string console_command(const string &cmd, int timeout_ms) {
  int fd = tcp_connect(g_config.battery_tcp_ip, g_config.battery_tcp_port, 5);
  if (fd < 0) return "";
  string full = cmd + "\r";
  if (send(fd, full.data(), full.size(), MSG_NOSIGNAL) != (ssize_t)full.size()) {
    close(fd);
    return "";
  }
  string buf, reply;
  char tmp[2048];
  auto deadline = chrono::steady_clock::now() + chrono::milliseconds(timeout_ms);
  while (chrono::steady_clock::now() < deadline && buf.size() < 256 * 1024) {
    long left = chrono::duration_cast<chrono::milliseconds>(deadline - chrono::steady_clock::now()).count();
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(fd, &rfds);
    struct timeval tv = {0, (int)std::min(left, 200L) * 1000};
    int r = select(fd + 1, &rfds, nullptr, nullptr, &tv);
    if (r < 0) break;
    if (r == 0) continue;
    ssize_t n = recv(fd, tmp, sizeof(tmp), 0);
    if (n <= 0) break;
    buf.append(tmp, n);
    reply = extract_reply(buf, cmd);
    if (!reply.empty()) break;
  }
  close(fd);
  return reply;
}

// Separa una línea en palabras
static vector<string> split_ws(const string &line) {
  vector<string> f;
  istringstream ss(line);
  string w;
  while (ss >> w) f.push_back(w);
  return f;
}

// --- "stat N": ciclos, SOH y contadores. Se comprueba "Device address N".
struct StatData {
  bool ok = false;
  int cycles = -1;
  int soh = -1;
  std::map<string, long> counters;
};
StatData parse_stat_reply(const string &reply, int expected_addr) {
  StatData d;
  istringstream iss(reply);
  string line;
  int addr = -1;
  while (getline(iss, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.rfind("Device address", 0) == 0) {
      string digits;
      for (char ch : line.substr(14)) if (isdigit((unsigned char)ch)) digits += ch;
      if (!digits.empty()) addr = stoi(digits);
      continue;
    }
    size_t colon = line.find(':');
    if (colon == string::npos) continue;
    string key = line.substr(0, colon);
    while (!key.empty() && key.back() == ' ') key.pop_back();
    string val = line.substr(colon + 1);
    size_t b = val.find_first_not_of(" \t");
    if (key.empty() || b == string::npos) continue;
    val = val.substr(b);
    if (val.empty() || !isdigit((unsigned char)val[0])) continue;
    string digits;
    for (char ch : val) { if (isdigit((unsigned char)ch)) digits += ch; else break; }
    try { d.counters[key] = stol(digits); } catch (...) {}
  }
  if (addr != expected_addr) return d; // respuesta de otra batería o incompleta
  auto it = d.counters.find("CYCLE Times");
  if (it == d.counters.end() || it->second < 0 || it->second > 100000) return d;
  d.cycles = (int)it->second;
  auto s = d.counters.find("SOH");
  // SOH 0 = el firmware del módulo no lo calcula (pasa en módulos antiguos): sin dato
  if (s != d.counters.end() && s->second >= 1 && s->second <= 100) d.soh = (int)s->second;
  d.ok = true;
  return d;
}

// Contadores de protecciones del BMS que se suman en "eventos de protección"
static const char *PROT_COUNTERS[] = {
    "COC Times", "COC2 Times", "DOC Times", "DOC2 Times", "COCA Times", "DOCA Times",
    "SC Times", "Bat OV Times", "Bat HV Times", "Bat LV Times", "Bat UV Times",
    "Pwr OV Times", "Pwr HV Times", "Pwr LV Times", "Pwr UV Times", "COT Times",
    "CUT Times", "DOT Times", "DUT Times", "CHT Times", "CLT Times", "DHT Times",
    "DLT Times", "Input OV Times"};

// --- "bat N": tabla de las 15 celdas (solo la respuesta ya validada por el eco)
vector<json> parse_bat_reply(const string &reply) {
  std::map<int, json> by_cell;
  istringstream iss(reply);
  string line;
  bool header = false;
  while (getline(iss, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.rfind("Battery", 0) == 0) { header = true; continue; }
    if (!header || line.empty() || !isdigit((unsigned char)line[0])) continue;
    vector<string> f = split_ws(line);
    // nº, mV, mA, m°C, estado base, estado V, estado I, estado T, SOC%, Coulomb, "mAH", BAL
    if (f.size() < 11) continue;
    try {
      int cell = stoi(f[0]);
      if (cell < 0 || cell > 14) continue;
      string soc = f[8];
      if (!soc.empty() && soc.back() == '%') soc.pop_back();
      long coulomb_mah = isdigit((unsigned char)f[9][0]) ? stol(f[9]) : 0;
      json c = {{"numero_celda", cell},
                {"voltage", stod(f[1]) / 1000.0},
                {"corriente", stod(f[2]) / 1000.0},
                {"temperatura", stod(f[3]) / 1000.0},
                {"estado", f[4]},
                {"estado_voltage", f[5]},
                {"estado_corriente", f[6]},
                {"estado_temperatura", f[7]},
                {"soc", stod(soc)},
                {"coulomb", coulomb_mah / 1000.0},
                // BAL es la ÚLTIMA columna ("65512 mAH N": el Coulomb ocupa dos palabras)
                {"balance", f.back() == "Y"}};
      by_cell[cell] = c;
    } catch (...) {
      continue;
    }
  }
  vector<json> cells;
  for (auto &kv : by_cell) cells.push_back(kv.second);
  return cells;
}

// --- "pwr": una fila por batería con los datos del BMS del módulo
struct PwrRow {
  bool present = false;
  long volt_mv = 0, curr_ma = 0, tempr = 0, tlow = 0, thigh = 0, vlow = 0, vhigh = 0;
  int tlow_id = -1, thigh_id = -1, vlow_id = -1, vhigh_id = -1;
  int coulomb_pct = -1;
  long mos_t = LONG_MIN;
  string base_st, volt_st, curr_st, temp_st, bv_st, bt_st, mt_st, sys_alarm;
};
std::map<int, PwrRow> parse_pwr_reply(const string &reply) {
  std::map<int, PwrRow> rows;
  std::map<string, int> col; // nombre de columna -> posición en la fila
  istringstream iss(reply);
  string line;
  while (getline(iss, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    vector<string> f = split_ws(line);
    if (f.empty()) continue;
    if (f[0] == "Power") {
      int idx = 0;
      for (auto &h : f) {
        col[h] = idx;
        idx += (h == "Time") ? 2 : 1; // la hora ocupa dos palabras (fecha y hora)
      }
      continue;
    }
    if (col.empty() || !isdigit((unsigned char)f[0][0])) continue;
    try {
      int id = stoi(f[0]);
      PwrRow r;
      auto get = [&](const string &k) -> string {
        auto it = col.find(k);
        return (it != col.end() && it->second < (int)f.size()) ? f[it->second] : string("");
      };
      auto num = [&](const string &k, long def) -> long {
        string v = get(k);
        if (v.empty() || v == "-") return def;
        if (v.back() == '%') v.pop_back();
        try { return stol(v); } catch (...) { return def; }
      };
      if (get("Volt") == "-" || get("Volt").empty() || get("Base.St") == "Absent") {
        rows[id] = r; // batería ausente
        continue;
      }
      r.volt_mv = num("Volt", 0);
      r.curr_ma = num("Curr", 0);
      r.tempr = num("Tempr", 0);
      r.tlow = num("Tlow", 0);
      r.thigh = num("Thigh", 0);
      r.tlow_id = (int)num("Tlow.Id", -1);
      r.thigh_id = (int)num("Thigh.Id", -1);
      r.vlow = num("Vlow", 0);
      r.vhigh = num("Vhigh", 0);
      r.vlow_id = (int)num("Vlow.Id", -1);
      r.vhigh_id = (int)num("Vhigh.Id", -1);
      r.coulomb_pct = (int)num("Coulomb", -1);
      r.mos_t = num("MosTempr", LONG_MIN);
      r.base_st = get("Base.St");
      r.volt_st = get("Volt.St");
      r.curr_st = get("Curr.St");
      r.temp_st = get("Temp.St");
      r.bv_st = get("B.V.St");
      r.bt_st = get("B.T.St");
      r.mt_st = get("M.T.St");
      r.sys_alarm = get("SysAlarm");
      // Fila válida solo si los datos básicos tienen sentido para 48 V
      r.present = r.volt_mv > 30000 && r.volt_mv < 60000 && r.coulomb_pct >= 0 &&
                  r.coulomb_pct <= 100;
      rows[id] = r;
    } catch (...) {
      continue;
    }
  }
  return rows;
}

// === DATOS DE CADA BATERÍA ===
struct BatteryData {
  int id = 0;
  PwrRow pwr;                  // última fila válida de "pwr" (datos del BMS del módulo)
  bool pwr_ok = false;         // hay datos de "pwr" utilizables
  int comm_fails = 0;          // lecturas "pwr" sin esta batería, seguidas
  vector<json> cells;          // detalle de "bat N"
  time_t cells_time = 0;
  int cycle_count = -1;        // -1 = aún sin valor verificado
  int soh = -1;                // SOH del BMS (de "stat N")
  long prot_events = -1;       // suma de contadores de protección (de "stat N")
  bool had_cell_alarm = false; // se publicó una alarma de celda que aún no se ha limpiado
};
vector<BatteryData> g_batteries;

// === CLIENTE MQTT NATIVO (3.1.1, QoS 0/1) ===
// Sustituye a "mosquitto_pub": no lanza procesos ni pasa la contraseña por
// línea de comandos.
static void mqtt_put_len(string &out, size_t len) {
  do {
    unsigned char b = len % 128;
    len /= 128;
    if (len > 0)
      b |= 0x80;
    out += (char)b;
  } while (len > 0);
}

static void mqtt_put_str(string &out, const string &s) {
  out += (char)((s.size() >> 8) & 0xFF);
  out += (char)(s.size() & 0xFF);
  out += s;
}

static bool mqtt_recv_exact(int fd, unsigned char *buf, size_t n) {
  size_t got = 0;
  while (got < n) {
    ssize_t r = recv(fd, buf + got, n - got, 0);
    if (r <= 0)
      return false;
    got += (size_t)r;
  }
  return true;
}

// Conecta (CONNECT + CONNACK). Si will_topic no está vacío, el broker publicará
// will_msg (retenido) en ese topic si la conexión se corta sin DISCONNECT.
static int mqtt_open(const AppConfig &cfg, const string &client_id,
                     const string &will_topic = "", const string &will_msg = "",
                     int keepalive_s = 60) {
  int fd = tcp_connect(cfg.mqtt_broker_ip, cfg.mqtt_broker_port, 5);
  if (fd < 0) return -1;
  bool use_auth = !cfg.mqtt_user.empty();
  string vh;
  mqtt_put_str(vh, "MQTT");
  vh += (char)0x04; // nivel de protocolo 3.1.1
  unsigned char cflags = 0x02; // clean session
  if (!will_topic.empty()) cflags |= 0x04 | 0x08 | 0x20; // will, QoS 1, retenido
  if (use_auth) {
    cflags |= 0x80;
    if (!cfg.mqtt_password.empty()) cflags |= 0x40;
  }
  vh += (char)cflags;
  vh += (char)((keepalive_s >> 8) & 0xFF);
  vh += (char)(keepalive_s & 0xFF);
  string pl;
  mqtt_put_str(pl, client_id);
  if (!will_topic.empty()) {
    mqtt_put_str(pl, will_topic);
    mqtt_put_str(pl, will_msg);
  }
  if (use_auth) {
    mqtt_put_str(pl, cfg.mqtt_user);
    if (!cfg.mqtt_password.empty()) mqtt_put_str(pl, cfg.mqtt_password);
  }
  string pkt;
  pkt += (char)0x10;
  mqtt_put_len(pkt, vh.size() + pl.size());
  pkt += vh;
  pkt += pl;
  unsigned char ack[4];
  if (send(fd, pkt.data(), pkt.size(), MSG_NOSIGNAL) != (ssize_t)pkt.size() ||
      !mqtt_recv_exact(fd, ack, 4) || ack[0] != 0x20 || ack[3] != 0x00) {
    close(fd);
    return -1;
  }
  return fd;
}

// PUBLISH por una conexión abierta (qos1: espera el PUBACK)
static bool mqtt_send_publish(int fd, const string &topic, const string &payload,
                              bool retain, bool qos1) {
  string body;
  mqtt_put_str(body, topic);
  if (qos1) {
    body += (char)0x00; // identificador de paquete 1
    body += (char)0x01;
  }
  body += payload;
  string pkt;
  pkt += (char)((qos1 ? 0x32 : 0x30) | (retain ? 0x01 : 0x00));
  mqtt_put_len(pkt, body.size());
  pkt += body;
  if (send(fd, pkt.data(), pkt.size(), MSG_NOSIGNAL) != (ssize_t)pkt.size()) return false;
  if (!qos1) return true;
  unsigned char pub_ack[4];
  return mqtt_recv_exact(fd, pub_ack, 4) && pub_ack[0] == 0x40 &&
         pub_ack[1] == 0x02 && pub_ack[2] == 0x00 && pub_ack[3] == 0x01;
}

static void mqtt_close(int fd) {
  const char bye[2] = {(char)0xE0, 0x00};
  send(fd, bye, 2, MSG_NOSIGNAL);
  close(fd);
}

// Publicación suelta: conecta, publica y desconecta (solo hilo principal).
// qos1 = true: espera la confirmación (PUBACK) del broker; se usa para el
// descubrimiento de Home Assistant, donde no se puede perder ningún mensaje.
bool mqtt_publish(const string &topic, const string &payload,
                  bool retain = false, bool qos1 = false) {
  int fd = mqtt_open(g_config, "pylontech_monitor");
  if (fd < 0) return false;
  bool ok = mqtt_send_publish(fd, topic, payload, retain, qos1);
  mqtt_close(fd);
  return ok;
}

// === CÁLCULOS, ALARMAS Y PUBLICACIÓN ===
static string alarm_text(bool alarm) { return alarm ? "ALARMA" : "OK"; }
static string topic_of(const string &suffix) {
  return g_config.mqtt_topic_base + "/" + suffix;
}
static string bat_id_str(int id) { return (id < 10 ? "0" : "") + to_string(id); }
static double r2(double x) { return round(x * 100) / 100; }
static double r1(double x) { return round(x * 10) / 10; }

// Un estado del BMS está en alarma si no es "Normal" (o vacío/"-" = sin dato)
static bool st_alarm(const string &s) { return !(s.empty() || s == "Normal" || s == "-"); }

// Las celdas de "bat N" se consideran actuales durante 15 minutos
static const int CELLS_MAX_AGE_S = 900;
static bool cells_fresh(const BatteryData &b) {
  return !b.cells.empty() && time(nullptr) - b.cells_time <= CELLS_MAX_AGE_S;
}

// Datos calculados de una batería
struct BatCalc {
  bool ok = false;               // hay datos del BMS (pwr) válidos
  double v = 0, i = 0, t = 0, soc = 0, p = 0;
  double cap_ah = -1;            // capacidad restante real (Ah): media de las celdas
  double full_ah = -1;           // capacidad total estimada = restante / SOC
  double energy_kwh = -1;
  double coulomb_legacy = -1;    // suma de las 15 celdas (compatibilidad con HA)
  string estado;
  bool al_v = false, al_i = false, al_t = false, al_bms = false, al_deseq = false, al_soc = false;
  string bms_detalle;
  int deseq_mv = -1, cmin = -1, cmax = -1;
  double vmin = -1, vmax = -1, t_mos = NAN, t_mod = NAN, soc_dev = 0;
  bool soc_dev_known = false;
};

static BatCalc calc_battery(const BatteryData &b) {
  BatCalc c;
  if (!b.pwr_ok) return c;
  const PwrRow &p = b.pwr;
  c.ok = true;
  c.v = p.volt_mv / 1000.0;
  c.i = p.curr_ma / 1000.0;
  c.soc = p.coulomb_pct;
  c.p = c.v * c.i;
  c.t = (p.tlow + p.thigh) / 2000.0; // media de la celda más fría y la más caliente
  c.t_mod = p.tempr / 1000.0;
  if (p.mos_t != LONG_MIN) c.t_mos = p.mos_t / 1000.0;
  c.estado = c.i > 0.1 ? "Cargando" : (c.i < -0.1 ? "Descargando" : "Inactiva");
  c.al_v = st_alarm(p.volt_st);
  c.al_i = st_alarm(p.curr_st);
  c.al_t = st_alarm(p.temp_st);
  // Alarmas del BMS que no dependen de una celda concreta
  vector<pair<string, string>> bms = {{"SysAlarm", p.sys_alarm}, {"B.V.St", p.bv_st},
                                      {"B.T.St", p.bt_st}, {"M.T.St", p.mt_st}};
  for (auto &kv : bms)
    if (st_alarm(kv.second)) {
      c.al_bms = true;
      c.bms_detalle += (c.bms_detalle.empty() ? "" : "; ") + kv.first + ": " + kv.second;
    }
  for (const char *bad : {"Protect", "Alarm", "Fault", "Error"})
    if (p.base_st == bad) {
      c.al_bms = true;
      c.bms_detalle += (c.bms_detalle.empty() ? "" : "; ") + string("Base.St: ") + p.base_st;
    }
  // Desequilibrio: celda más alta - más baja (del BMS, en cada lectura)
  if (p.vhigh > 0 && p.vlow > 0) {
    c.deseq_mv = (int)(p.vhigh - p.vlow);
    c.vmax = p.vhigh / 1000.0;
    c.vmin = p.vlow / 1000.0;
    c.cmax = p.vhigh_id;
    c.cmin = p.vlow_id;
    // Por encima de 3,45 V (final de carga, BMS balanceando) la dispersión es normal
    c.al_deseq = c.deseq_mv > g_config.cell_imbalance_mv && p.vhigh < 3450;
  }
  // Con el detalle de celdas: estados por celda, capacidad y energía
  if (cells_fresh(b)) {
    double t_sum = 0, ah_sum = 0;
    for (const auto &cell : b.cells) {
      t_sum += cell["temperatura"].get<double>();
      ah_sum += cell["coulomb"].get<double>();
      if (st_alarm(cell["estado_voltage"].get<string>())) c.al_v = true;
      if (st_alarm(cell["estado_corriente"].get<string>())) c.al_i = true;
      if (st_alarm(cell["estado_temperatura"].get<string>())) c.al_t = true;
    }
    int n = b.cells.size();
    c.t = t_sum / n;
    c.cap_ah = ah_sum / n;
    c.coulomb_legacy = ah_sum;
    c.energy_kwh = c.v * c.cap_ah / 1000.0;
    if (c.soc >= 10) c.full_ah = c.cap_ah / (c.soc / 100.0);
  }
  return c;
}

static double median_of(vector<double> v) {
  std::sort(v.begin(), v.end());
  size_t n = v.size();
  return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

// Alarma de SOC: cada batería se compara con la MEDIANA de las de su mismo
// tamaño (capacidad total estimada parecida, ±15 %), porque los módulos
// pequeños suben y bajan de SOC más deprisa que los grandes.
static void apply_soc_groups(vector<BatCalc> &cs) {
  vector<int> known;
  for (int k = 0; k < (int)cs.size(); ++k)
    if (cs[k].ok && cs[k].full_ah > 0) known.push_back(k);
  std::sort(known.begin(), known.end(),
            [&](int a, int b) { return cs[a].full_ah < cs[b].full_ah; });
  vector<vector<int>> groups;
  for (int k : known) {
    if (groups.empty() || cs[k].full_ah > cs[groups.back()[0]].full_ah * 1.15)
      groups.push_back({});
    groups.back().push_back(k);
  }
  for (auto &g : groups) {
    if (g.size() < 2) continue; // sin baterías parecidas con las que comparar
    vector<double> socs;
    for (int k : g) socs.push_back(cs[k].soc);
    double med = median_of(socs);
    for (int k : g) {
      cs[k].soc_dev = cs[k].soc - med;
      cs[k].soc_dev_known = true;
      cs[k].al_soc = std::fabs(cs[k].soc_dev) > g_config.soc_alarm_threshold;
    }
  }
}

static vector<BatCalc> calc_all() {
  vector<BatCalc> cs;
  for (const auto &b : g_batteries) cs.push_back(calc_battery(b));
  apply_soc_groups(cs);
  return cs;
}

static bool comm_alarm_of(const BatteryData &bat) {
  return bat.comm_fails >= g_config.comm_alarm_failures;
}

// Celdas en bruto (detalle) de una batería: web y BASE/batNN; y alarmas de celda
void publish_raw_battery(int battery_index, bool to_mqtt) {
  if (battery_index >= (int)g_batteries.size())
    return;
  auto &bat = g_batteries[battery_index];
  string bat_id = bat_id_str(bat.id);
  if (!cells_fresh(bat)) {
    live_set_bat("raw", "bat" + bat_id, json::object());
    live_set_bat("cell_alarms", "bat" + bat_id,
                 json{{"num_celdas", 0}, {"celdas", json::object()}});
    return;
  }

  json celdas;
  json cells_in_alarm = json::object();
  for (const auto &cell : bat.cells) {
    int num = cell["numero_celda"].get<int>();
    celdas[to_string(num)] = {
        {"voltage", cell["voltage"]},
        {"corriente", cell["corriente"]},
        {"temperatura", cell["temperatura"]},
        {"estado", cell["estado"]},
        {"estado_voltage", cell["estado_voltage"]},
        {"estado_corriente", cell["estado_corriente"]},
        {"estado_temperatura", cell["estado_temperatura"]},
        {"soc", cell["soc"]},
        {"coulomb", cell["coulomb"]},
        {"balance", cell["balance"]}};

    // Alarmas a nivel de celda: solo los parámetros que no están en "Normal"
    json c = json::object();
    if (st_alarm(cell["estado_voltage"].get<string>()))
      c["voltage"] = {{"estado", cell["estado_voltage"]}, {"valor", cell["voltage"]}};
    if (st_alarm(cell["estado_corriente"].get<string>()))
      c["corriente"] = {{"estado", cell["estado_corriente"]}, {"valor", cell["corriente"]}};
    if (st_alarm(cell["estado_temperatura"].get<string>()))
      c["temperatura"] = {{"estado", cell["estado_temperatura"]}, {"valor", cell["temperatura"]}};
    if (!c.empty()) cells_in_alarm[to_string(num)] = c;
  }

  live_set_bat("raw", "bat" + bat_id, celdas);
  live_set_bat("cell_alarms", "bat" + bat_id,
               json{{"num_celdas", (int)cells_in_alarm.size()},
                    {"celdas", cells_in_alarm}});
  if (!to_mqtt) return;
  string topic = topic_of("bat" + bat_id);
  if (!mqtt_publish(topic, celdas.dump()))
    log_message("❌ MQTT error: " + topic);

  // Alarmas de celda: solo si hay alguna; al desaparecer se envía una vez
  // el estado vacío para que Home Assistant vuelva a 0.
  bool has_alarm = !cells_in_alarm.empty();
  if (has_alarm || bat.had_cell_alarm) {
    string atopic = topic_of("bat" + bat_id + "/alarmas");
    json payload = {{"num_celdas", (int)cells_in_alarm.size()},
                    {"celdas", cells_in_alarm}};
    if (mqtt_publish(atopic, payload.dump())) {
      bat.had_cell_alarm = has_alarm;
      log_message(has_alarm ? "⚠️ MQTT alarma de celdas: " + atopic
                            : "✅ MQTT alarma de celdas despejada: " + atopic);
    } else {
      log_message("❌ MQTT error: " + atopic);
    }
  }
}

static json num_or_null(double v, bool known) { return known ? json(v) : json(nullptr); }
static json int_or_null(int v, bool known) { return known ? json(v) : json(nullptr); }

// Resumen por batería (BASE/total_battery)
static json build_total_battery(const vector<BatCalc> &cs) {
  json total_msg = json::object();
  for (int k = 0; k < (int)g_batteries.size(); ++k) {
    const auto &bat = g_batteries[k];
    const BatCalc &c = cs[k];
    string key = "battery_" + to_string(bat.id);
    bool comm = comm_alarm_of(bat);
    json cyc = bat.cycle_count >= 0 ? json(bat.cycle_count) : json(nullptr);
    json soh = bat.soh >= 0 ? json(bat.soh) : json(nullptr);
    json ev = bat.prot_events >= 0 ? json(bat.prot_events) : json(nullptr);
    if (!c.ok) {
      // Batería sin datos: se publica igualmente con su alarma de comunicación
      total_msg[key] = {{"no_battery", bat.id}, {"voltage", nullptr}, {"corriente", nullptr},
                        {"temperatura", nullptr}, {"soc", nullptr}, {"potencia", nullptr},
                        {"energia", nullptr}, {"capacidad_ah", nullptr},
                        {"estado", "Sin comunicación"}, {"alarma_voltage", nullptr},
                        {"alarma_corriente", nullptr}, {"alarma_temperatura", nullptr},
                        {"alarma_soc", nullptr}, {"desviacion_soc", nullptr},
                        {"alarma_desequilibrio", nullptr}, {"alarma_bms", nullptr},
                        {"detalle_bms", nullptr}, {"desequilibrio_mv", nullptr},
                        {"v_celda_min", nullptr}, {"v_celda_max", nullptr},
                        {"celda_min", nullptr}, {"celda_max", nullptr},
                        {"temp_mos", nullptr}, {"temp_modulo", nullptr},
                        {"alarma_comunicacion", alarm_text(comm)},
                        {"fallos_comunicacion", bat.comm_fails}, {"coulomb", nullptr},
                        {"cycle", cyc}, {"soh", soh}, {"eventos_proteccion", ev}};
      continue;
    }
    total_msg[key] = {
        {"no_battery", bat.id},
        {"voltage", r2(c.v)},
        {"corriente", r2(c.i)},
        {"temperatura", r2(c.t)},
        {"soc", r2(c.soc)},
        {"potencia", r2(c.p)},
        {"energia", num_or_null(round(c.energy_kwh * 1000) / 1000.0, c.energy_kwh >= 0)},
        {"capacidad_ah", num_or_null(r2(c.cap_ah), c.cap_ah >= 0)},
        {"estado", c.estado},
        {"alarma_voltage", alarm_text(c.al_v)},
        {"alarma_corriente", alarm_text(c.al_i)},
        {"alarma_temperatura", alarm_text(c.al_t)},
        {"alarma_soc", alarm_text(c.al_soc)},
        {"desviacion_soc", num_or_null(r1(c.soc_dev), c.soc_dev_known)},
        {"alarma_desequilibrio", alarm_text(c.al_deseq)},
        {"alarma_bms", alarm_text(c.al_bms)},
        {"detalle_bms", c.bms_detalle},
        {"desequilibrio_mv", int_or_null(c.deseq_mv, c.deseq_mv >= 0)},
        {"v_celda_min", num_or_null(c.vmin, c.vmin > 0)},
        {"v_celda_max", num_or_null(c.vmax, c.vmax > 0)},
        {"celda_min", int_or_null(c.cmin, c.cmin >= 0)},
        {"celda_max", int_or_null(c.cmax, c.cmax >= 0)},
        {"temp_mos", num_or_null(r1(c.t_mos), !std::isnan(c.t_mos))},
        {"temp_modulo", num_or_null(r1(c.t_mod), !std::isnan(c.t_mod))},
        {"alarma_comunicacion", alarm_text(comm)},
        {"fallos_comunicacion", bat.comm_fails},
        {"coulomb", num_or_null(r2(c.coulomb_legacy), c.coulomb_legacy >= 0)},
        {"cycle", cyc},
        {"soh", soh},
        {"eventos_proteccion", ev}};
  }
  return total_msg;
}

// Totales del sistema. Voltaje y temperatura: media de las baterías que
// comunican; corriente, energía y capacidad: suma. SOC: ponderado por la
// capacidad total de cada batería (Ah restantes / Ah totales). Alarmas: saltan
// si CUALQUIER batería las tiene; la general reúne todas (y comunicación).
static json build_total_system(const vector<BatCalc> &cs) {
  int valid = 0, comm_n = 0, cyc_max = -1, soh_min = -1, deseq_max = -1;
  double vsum = 0, isum = 0, tsum = 0, soc_sum = 0, e_sum = 0, cap_sum = 0, leg_sum = 0,
         w_soc = 0, w_full = 0, dev_max = 0;
  bool all_full = true, e_known = false, cap_known = false;
  bool av = false, ai = false, at = false, as = false, ad = false, ab = false;
  for (int k = 0; k < (int)g_batteries.size(); ++k) {
    const auto &bat = g_batteries[k];
    const BatCalc &c = cs[k];
    if (comm_alarm_of(bat)) comm_n++;
    if (bat.cycle_count > cyc_max) cyc_max = bat.cycle_count;
    if (bat.soh >= 0 && (soh_min < 0 || bat.soh < soh_min)) soh_min = bat.soh;
    if (!c.ok) continue;
    valid++;
    vsum += c.v;
    isum += c.i;
    tsum += c.t;
    soc_sum += c.soc;
    if (c.full_ah > 0) { w_soc += c.soc * c.full_ah; w_full += c.full_ah; } else all_full = false;
    if (c.energy_kwh >= 0) { e_sum += c.energy_kwh; e_known = true; }
    if (c.cap_ah >= 0) { cap_sum += c.cap_ah; cap_known = true; }
    if (c.coulomb_legacy >= 0) leg_sum += c.coulomb_legacy;
    if (c.deseq_mv > deseq_max) deseq_max = c.deseq_mv;
    if (c.soc_dev_known) dev_max = std::max(dev_max, std::fabs(c.soc_dev));
    av |= c.al_v; ai |= c.al_i; at |= c.al_t; as |= c.al_soc; ad |= c.al_deseq; ab |= c.al_bms;
  }
  bool comm_any = comm_n > 0;
  json cyc = cyc_max >= 0 ? json(cyc_max) : json(nullptr);
  json soh = soh_min >= 0 ? json(soh_min) : json(nullptr);
  if (valid == 0) {
    return {{"voltage", nullptr}, {"corriente", nullptr}, {"temperatura", nullptr},
            {"soc", nullptr}, {"potencia", nullptr}, {"energia", nullptr},
            {"capacidad_ah", nullptr}, {"estado", "Sin comunicación"},
            {"alarma_voltage", nullptr}, {"alarma_corriente", nullptr},
            {"alarma_temperatura", nullptr}, {"alarma_soc", nullptr},
            {"alarma_desequilibrio", nullptr}, {"alarma_bms", nullptr},
            {"alarma_comunicacion", alarm_text(comm_any)},
            {"alarma_general", alarm_text(comm_any)}, {"desviacion_soc_max", nullptr},
            {"desequilibrio_max_mv", nullptr}, {"baterias_activas", 0},
            {"baterias_sin_comunicacion", comm_n}, {"coulomb", nullptr}, {"cycle", cyc},
            {"soh_min", soh}};
  }
  double v_avg = vsum / valid;
  double soc = (all_full && w_full > 0) ? w_soc / w_full : soc_sum / valid;
  string estado = isum > 0.5 ? "Cargando" : (isum < -0.5 ? "Descargando" : "Inactiva");
  bool general = av || ai || at || as || ad || ab || comm_any;
  return {{"voltage", r2(v_avg)},
          {"corriente", r2(isum)},
          {"temperatura", r2(tsum / valid)},
          {"soc", r2(soc)},
          {"potencia", r2(v_avg * isum)},
          {"energia", num_or_null(round(e_sum * 1000) / 1000.0, e_known)},
          {"capacidad_ah", num_or_null(r2(cap_sum), cap_known)},
          {"estado", estado},
          {"alarma_voltage", alarm_text(av)},
          {"alarma_corriente", alarm_text(ai)},
          {"alarma_temperatura", alarm_text(at)},
          {"alarma_soc", alarm_text(as)},
          {"alarma_desequilibrio", alarm_text(ad)},
          {"alarma_bms", alarm_text(ab)},
          {"alarma_comunicacion", alarm_text(comm_any)},
          {"alarma_general", alarm_text(general)},
          {"desviacion_soc_max", r1(dev_max)},
          {"desequilibrio_max_mv", int_or_null(deseq_max, deseq_max >= 0)},
          {"baterias_activas", valid},
          {"baterias_sin_comunicacion", comm_n},
          {"coulomb", r2(leg_sum)},
          {"cycle", cyc},
          {"soh_min", soh}};
}

// Recalcula todo, actualiza la web y (si to_mqtt) publica los totales
static void update_totals(bool to_mqtt) {
  vector<BatCalc> cs = calc_all();
  json tb = build_total_battery(cs);
  json ts = build_total_system(cs);
  live_set("batteries", tb);
  live_set("system", ts);
  if (!to_mqtt) return;
  bool ok1 = mqtt_publish(topic_of("total_battery"), tb.dump());
  bool ok2 = mqtt_publish(topic_of("total_system"), ts.dump());
  if (ok1 && ok2)
    log_message("✅ MQTT totales publicados (" + to_string((int)ts.value("baterias_activas", 0)) +
                " baterías con datos)");
  else
    log_message("❌ MQTT error al publicar los totales");
}

// === AUTODESCUBRIMIENTO DE HOME ASSISTANT ===
// Publica (con retención) la configuración de las entidades. Para las
// baterías que sobran (hasta 16) publica la configuración vacía, lo que
// elimina sus entidades en Home Assistant.
static const char *NODE = "pylontech_monitor";

// Si un mensaje falla (tras 3 intentos) se abandona toda la publicación: no
// tiene sentido seguir si el broker no responde (antes podía bloquear horas).
static bool g_disc_failed = false;
static bool discovery_put(const string &component, const string &objid,
                          json cfg) {
  if (g_disc_failed) return false;
  string topic = g_config.mqtt_discovery_prefix + "/" + component + "/" + NODE +
                 "/" + objid + "/config";
  if (cfg.is_object()) {
    // Disponibilidad: "offline" al instante si la app cae (mensaje de última voluntad)
    cfg["availability_topic"] = topic_of("estado_app");
    cfg["payload_available"] = "online";
    cfg["payload_not_available"] = "offline";
  }
  string payload = cfg.is_null() ? "" : cfg.dump();
  for (int intento = 0; intento < 3; ++intento)
    if (mqtt_publish(topic, payload, true, true)) return true;
  g_disc_failed = true;
  return false;
}

static json device_json(const string &ident, const string &name,
                        const string &via = "") {
  json d = {{"identifiers", json::array({ident})},
            {"name", name},
            {"manufacturer", "Pylontech"},
            {"model", "Baterías de litio de baja tensión"}};
  if (!via.empty()) d["via_device"] = via;
  return d;
}

struct DiscField {
  const char *key, *name, *unit, *dclass;
  bool measurement;
};
static const DiscField DISC_FIELDS[] = {
    {"voltage", "Voltaje", "V", "voltage", true},
    {"corriente", "Corriente", "A", "current", true},
    {"temperatura", "Temperatura", "°C", "temperature", true},
    {"soc", "SOC", "%", "battery", true},
    {"potencia", "Potencia", "W", "power", true},
    {"energia", "Energía almacenada", "kWh", "energy_storage", true},
    {"capacidad_ah", "Capacidad restante", "Ah", "", true},
    {"coulomb", "Capacidad", "Ah", "", true},
    {"cycle", "Ciclos", "", "", true},
    {"estado", "Estado", "", "", false}};
struct DiscAlarm { const char *key, *name; };
static const DiscAlarm DISC_ALARMS[] = {
    {"alarma_voltage", "Alarma de voltaje"},
    {"alarma_corriente", "Alarma de corriente"},
    {"alarma_temperatura", "Alarma de temperatura"},
    {"alarma_soc", "Alarma de SOC"},
    {"alarma_comunicacion", "Alarma de comunicación"},
    {"alarma_desequilibrio", "Alarma de desequilibrio de celdas"},
    {"alarma_bms", "Alarma del BMS"}};
static const DiscField DISC_BAT_EXTRA[] = {
    {"desviacion_soc", "Desviación de SOC", "%", "", true},
    {"soh", "SOH", "%", "", true},
    {"desequilibrio_mv", "Desequilibrio de celdas", "mV", "", true},
    {"v_celda_min", "Celda más baja", "V", "voltage", true},
    {"v_celda_max", "Celda más alta", "V", "voltage", true},
    {"celda_min", "Nº de la celda más baja", "", "", false},
    {"celda_max", "Nº de la celda más alta", "", "", false},
    {"temp_mos", "Temperatura MOSFET", "°C", "temperature", true},
    {"temp_modulo", "Temperatura del BMS", "°C", "temperature", true}};
static const DiscField DISC_SYS_EXTRA[] = {
    {"desviacion_soc_max", "Desviación máxima de SOC", "%", "", true},
    {"baterias_activas", "Baterías con comunicación", "", "", true},
    {"baterias_sin_comunicacion", "Baterías sin comunicación", "", "", true},
    {"soh_min", "SOH mínimo", "%", "", true},
    {"desequilibrio_max_mv", "Desequilibrio máximo de celdas", "mV", "", true}};

static json sensor_cfg(const string &uid, const string &name,
                       const string &topic, const string &tmpl,
                       const DiscField &f, const json &device) {
  json c = {{"name", name},          {"unique_id", uid},
            {"state_topic", topic},  {"value_template", tmpl},
            {"has_entity_name", true}, {"device", device},
            {"expire_after", 300}};
  if (string(f.unit) != "") c["unit_of_measurement"] = f.unit;
  if (string(f.dclass) != "") c["device_class"] = f.dclass;
  if (f.measurement) c["state_class"] = "measurement";
  return c;
}

static json alarm_cfg(const string &uid, const string &name,
                      const string &topic, const string &tmpl,
                      const json &device) {
  return {{"name", name},           {"unique_id", uid},
          {"state_topic", topic},   {"value_template", tmpl},
          {"payload_on", "ALARMA"}, {"payload_off", "OK"},
          {"device_class", "problem"}, {"has_entity_name", true},
          {"device", device},       {"expire_after", 300}};
}

bool publish_discovery() {
  g_disc_failed = false;
  bool ok = true;
  const string sys_ident = string(NODE) + "_sistema";
  json sys_dev = device_json(sys_ident, "Pylontech Sistema");
  string sys_topic = topic_of("total_system");

  for (const auto &f : DISC_FIELDS)
    ok &= discovery_put("sensor", string("sistema_") + f.key,
                        sensor_cfg(string(NODE) + "_sistema_" + f.key,
                                   f.name, sys_topic,
                                   string("{{ value_json.") + f.key + " | default(none) }}", f,
                                   sys_dev));
  for (const auto &f : DISC_SYS_EXTRA)
    ok &= discovery_put("sensor", string("sistema_") + f.key,
                        sensor_cfg(string(NODE) + "_sistema_" + f.key, f.name,
                                   sys_topic, string("{{ value_json.") + f.key + " | default(none) }}",
                                   f, sys_dev));
  // Última lectura verificada de los ciclos (topic BASE/ciclos)
  ok &= discovery_put(
      "sensor", "sistema_ciclos_verificado",
      json{{"name", "Última lectura de ciclos"},
           {"unique_id", string(NODE) + "_sistema_ciclos_verificado"},
           {"state_topic", topic_of("ciclos")},
           {"value_template", "{{ value_json.verificado }}"},
           {"device_class", "timestamp"},
           {"has_entity_name", true},
           {"device", sys_dev}});
  for (const auto &a : DISC_ALARMS)
    ok &= discovery_put("binary_sensor", string("sistema_") + a.key,
                        alarm_cfg(string(NODE) + "_sistema_" + a.key, a.name,
                                  sys_topic,
                                  string("{{ value_json.") + a.key + " | default(none) }}",
                                  sys_dev));
  ok &= discovery_put("binary_sensor", "sistema_alarma_general",
                      alarm_cfg(string(NODE) + "_sistema_alarma_general",
                                "Alarma general", sys_topic,
                                "{{ value_json.alarma_general | default(none) }}", sys_dev));

  for (int n = 1; n <= 16; ++n) {
    string id = bat_id_str(n);
    string pre = "bat" + id + "_";
    bool active = n <= g_config.num_batteries;
    json dev = device_json(string(NODE) + "_bat" + id, "Pylontech Batería " + id,
                           sys_ident);
    string tb = topic_of("total_battery");
    string base = "value_json.battery_" + to_string(n) + ".";

    for (const auto &f : DISC_FIELDS)
      ok &= discovery_put(
          "sensor", pre + f.key,
          active ? sensor_cfg(string(NODE) + "_" + pre + f.key, f.name, tb,
                              "{{ " + base + f.key + " | default(none) }}", f, dev)
                 : json(nullptr));
    for (const auto &f : DISC_BAT_EXTRA)
      ok &= discovery_put(
          "sensor", pre + f.key,
          active ? sensor_cfg(string(NODE) + "_" + pre + f.key, f.name, tb,
                              "{{ " + base + f.key + " | default(none) }}", f, dev)
                 : json(nullptr));
    for (const auto &a : DISC_ALARMS) {
      json cfg = alarm_cfg(string(NODE) + "_" + pre + a.key, a.name, tb,
                           "{{ " + base + a.key + " | default(none) }}", dev);
      if (string(a.key) == "alarma_bms") {
        cfg["json_attributes_topic"] = tb;
        cfg["json_attributes_template"] =
            "{{ {'detalle': value_json.battery_" + to_string(n) + ".detalle_bms} | tojson }}";
      }
      if (string(a.key) == "alarma_desequilibrio") {
        cfg["json_attributes_topic"] = tb;
        cfg["json_attributes_template"] =
            "{{ {'desequilibrio_mv': value_json.battery_" + to_string(n) +
            ".desequilibrio_mv, 'celda_min': value_json.battery_" + to_string(n) +
            ".celda_min, 'celda_max': value_json.battery_" + to_string(n) + ".celda_max} | tojson }}";
      }
      ok &= discovery_put("binary_sensor", pre + a.key, active ? cfg : json(nullptr));
    }

    // Eventos de protección del BMS (suma) con todos los contadores de "stat" como atributos
    json eventos = {{"name", "Eventos de protección"},
                    {"unique_id", string(NODE) + "_" + pre + "eventos_proteccion"},
                    {"state_topic", topic_of("bat" + id + "/estadisticas")},
                    {"value_template", "{{ value_json.eventos_proteccion | default(none) }}"},
                    {"json_attributes_topic", topic_of("bat" + id + "/estadisticas")},
                    {"json_attributes_template", "{{ value_json.contadores | tojson }}"},
                    {"state_class", "measurement"},
                    {"icon", "mdi:shield-alert-outline"},
                    {"has_entity_name", true},
                    {"device", dev}};
    ok &= discovery_put("sensor", pre + "eventos_proteccion",
                        active ? eventos : json(nullptr));

    // Celdas en alarma (solo existe el topic cuando hay alguna)
    string atopic = topic_of("bat" + id + "/alarmas");
    json cell_alarm = {{"name", "Celdas en alarma"},
                       {"unique_id", string(NODE) + "_" + pre + "celdas_alarma"},
                       {"state_topic", atopic},
                       {"value_template", "{{ value_json.num_celdas | default(0) }}"},
                       {"json_attributes_topic", atopic},
                       {"json_attributes_template", "{{ value_json.celdas | tojson }}"},
                       {"state_class", "measurement"},
                       {"has_entity_name", true},
                       {"device", dev}};
    ok &= discovery_put("sensor", pre + "celdas_alarma",
                        active ? cell_alarm : json(nullptr));

    // Datos completos de las 15 celdas como atributos (voltaje, corriente,
    // temperatura, estados, SOC, coulomb y balanceo). Excluir del recorder.
    json celdas_attr = {{"name", "Celdas"},
                        {"unique_id", string(NODE) + "_" + pre + "celdas"},
                        {"state_topic", topic_of("bat" + id)},
                        {"value_template", "{{ value_json | length }}"},
                        {"json_attributes_topic", topic_of("bat" + id)},
                        {"icon", "mdi:table"},
                        {"has_entity_name", true},
                        {"expire_after", 300},
                        {"device", dev}};
    ok &= discovery_put("sensor", pre + "celdas",
                        active ? celdas_attr : json(nullptr));

    // Opcional: voltaje y temperatura de cada celda
    for (int cn = 0; cn <= 14; ++cn) {
      string cid = (cn < 10 ? "0" : "") + to_string(cn);
      string cbase = "value_json['" + to_string(cn) + "'].";
      bool cact = active && g_config.mqtt_discovery_celdas;
      for (const char *key : {"voltage", "temperatura"}) {
        bool is_v = string(key) == "voltage";
        DiscField f = is_v ? DiscField{"voltage", "", "V", "voltage", true}
                           : DiscField{"temperatura", "", "°C", "temperature", true};
        string name = string("Celda ") + cid + (is_v ? " voltaje" : " temperatura");
        string oid = pre + "celda" + cid + "_" + key;
        ok &= discovery_put(
            "sensor", oid,
            cact ? sensor_cfg(string(NODE) + "_" + oid, name,
                              topic_of("bat" + id), "{{ " + cbase + key + " }}",
                              f, dev)
                 : json(nullptr));
      }
    }
  }
  return ok;
}

// Publica el autodescubrimiento al arrancar y cada vez que cambia algo que
// le afecta; si el broker no responde, lo reintenta en la siguiente ocasión.
static string g_discovery_sig;
void maybe_publish_discovery() {
  if (!g_config.mqtt_discovery) {
    g_discovery_sig.clear();
    return;
  }
  string sig = g_config.mqtt_discovery_prefix + "|" + g_config.mqtt_topic_base +
               "|" + to_string(g_config.num_batteries) + "|" +
               (g_config.mqtt_discovery_celdas ? "c" : "-");
  if (sig == g_discovery_sig)
    return;
  log_message("📡 Publicando autodescubrimiento de Home Assistant...");
  if (publish_discovery()) {
    g_discovery_sig = sig;
    log_message("✅ Autodescubrimiento publicado");
  } else {
    log_message("❌ Autodescubrimiento incompleto; se reintentará");
  }
}

// === LECTURA VERIFICADA DE LOS CICLOS (no bloqueante) ===
// Los ciclos de trabajo (comando "stat N") se leen al arrancar y después cada
// cycles_interval_hours (12 h por defecto). Una lectura solo se acepta si es
// numérica y se repite igual en dos consultas seguidas (las comunicaciones son
// frágiles y a veces llega una respuesta cortada). Si una batería no consigue
// verificarse, NO se bloquea nada: sigue la lectura del resto y se reintenta
// en el siguiente ciclo. Mientras tanto se mantiene su último valor verificado.
struct CycleState {
  int value = -1;      // último valor verificado (-1 = ninguno)
  int cand = -1;       // lectura pendiente de confirmar
  time_t verified = 0; // cuándo se verificó
};
static vector<CycleState> g_cyc;

static json cycles_json(bool *all_ok = nullptr) {
  json vals = json::object();
  json pend = json::array();
  int maxv = -1, ver = 0;
  time_t last = 0, next = 0;
  long interval = g_config.cycles_interval_hours * 3600L;
  for (int i = 0; i < (int)g_cyc.size(); ++i) {
    if (g_cyc[i].value >= 0) {
      vals[to_string(i + 1)] = g_cyc[i].value;
      maxv = std::max(maxv, g_cyc[i].value);
      ver++;
      last = std::max(last, g_cyc[i].verified);
      time_t due = g_cyc[i].verified + interval;
      if (next == 0 || due < next) next = due;
    } else {
      pend.push_back(i + 1);
    }
  }
  if (all_ok) *all_ok = pend.empty() && !g_cyc.empty();
  return {{"estado", pend.empty() ? "ok" : (ver == 0 ? "leyendo" : "parcial")},
          {"pendientes", pend},
          {"verificadas", ver},
          {"total", (int)g_cyc.size()},
          {"ultima_lectura", (long long)last},
          {"proxima_lectura", (long long)next},
          {"maximo", maxv >= 0 ? json(maxv) : json(nullptr)},
          {"valores", vals},
          {"intervalo_horas", g_config.cycles_interval_hours}};
}

static bool publish_ciclos() {
  json c = cycles_json();
  time_t last = (time_t)c["ultima_lectura"].get<long long>();
  struct tm tmv;
  gmtime_r(&last, &tmv);
  char buf[32];
  strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tmv);
  json payload = {{"baterias", c["valores"]},
                  {"maximo", c["maximo"]},
                  {"pendientes", c["pendientes"]},
                  {"verificado", buf}};
  return mqtt_publish(topic_of("ciclos"), payload.dump(), true, true);
}

static void resize_batteries(int n) {
  g_batteries.resize(n);
  for (int k = 0; k < n; ++k) g_batteries[k].id = k + 1;
}

// Publica los contadores del BMS de una batería (retenido)
static void publish_stats(int id, const StatData &d, long events) {
  json cont = json::object();
  for (auto &kv : d.counters) cont[kv.first] = kv.second;
  json payload = {{"ciclos", d.cycles},
                  {"soh", d.soh >= 0 ? json(d.soh) : json(nullptr)},
                  {"eventos_proteccion", events},
                  {"contadores", cont}};
  mqtt_publish(topic_of("bat" + bat_id_str(id) + "/estadisticas"), payload.dump(), true, true);
}

// Lee y verifica los ciclos (y SOH y contadores) de las baterías que lo
// necesitan (sin valor o con el valor más viejo que el intervalo). A lo sumo 3
// consultas por batería; la respuesta debe ser de esa batería ("Device address").
static void cycles_phase() {
  int n = g_config.num_batteries;
  g_cyc.resize(n);
  time_t now = time(nullptr);
  long interval = g_config.cycles_interval_hours * 3600L;
  vector<int> due;
  for (int i = 0; i < n; ++i) {
    if (g_cyc[i].value < 0 || now - g_cyc[i].verified >= interval) {
      g_cyc[i].cand = -1;
      due.push_back(i + 1);
    }
  }
  if (due.empty()) return;

  log_message("📊 Leyendo ciclos, SOH y contadores de " + to_string(due.size()) +
              " batería(s) (doble lectura para verificar)...");
  bool changed = false;
  for (int attempt = 0; attempt < 3 && !due.empty(); ++attempt) {
    vector<int> still;
    for (int id : due) {
      StatData d = parse_stat_reply(console_command("stat " + to_string(id), 5000), id);
      CycleState &c = g_cyc[id - 1];
      if (!d.ok) {
        c.cand = -1;
        still.push_back(id);
        log_message("⚠️ Batería " + to_string(id) + ": respuesta de stat no válida");
      } else if (d.cycles == c.cand) {
        c.value = d.cycles;
        c.verified = time(nullptr);
        c.cand = -1;
        changed = true;
        long events = 0;
        for (const char *k : PROT_COUNTERS) {
          auto it = d.counters.find(k);
          if (it != d.counters.end()) events += it->second;
        }
        if (id - 1 < (int)g_batteries.size()) {
          g_batteries[id - 1].soh = d.soh;
          g_batteries[id - 1].prot_events = events;
        }
        publish_stats(id, d, events);
        log_message("   Batería " + to_string(id) + ": ciclos = " + to_string(d.cycles) +
                    ", SOH = " + (d.soh >= 0 ? to_string(d.soh) + " %" : string("-")) +
                    ", eventos de protección = " + to_string(events) + " (verificado)");
      } else {
        c.cand = d.cycles;
        still.push_back(id);
      }
      this_thread::sleep_for(chrono::milliseconds(g_config.delay_between_batteries));
    }
    due = still;
  }

  for (int i = 0; i < n && i < (int)g_batteries.size(); ++i)
    g_batteries[i].cycle_count = g_cyc[i].value;
  live_set("ciclos", cycles_json());

  if (!due.empty()) {
    string lst;
    for (int id : due) lst += (lst.empty() ? "" : ", ") + to_string(id);
    log_message("⚠️ Ciclos sin verificar en las baterías: " + lst +
                " (no se bloquea nada; se reintentará en el siguiente ciclo)");
  }
  if (changed) {
    json c = cycles_json();
    log_message("✅ Ciclos verificados: " + to_string(c["verificadas"].get<int>()) + "/" +
                to_string(c["total"].get<int>()) + ", máximo " +
                (c["maximo"].is_null() ? string("-") : to_string(c["maximo"].get<int>())));
    log_message(publish_ciclos() ? "✅ MQTT ciclos: " + topic_of("ciclos")
                                 : "❌ MQTT error: " + topic_of("ciclos"));
  }
}

// (g_last_loop, g_last_pwr_ok y STALE_S están declarados al principio)
static bool service_healthy() {
  return time(nullptr) - g_last_loop.load() < STALE_S;
}

// Conexión MQTT permanente con "mensaje de última voluntad": si el proceso
// muere, el broker publica "offline" en BASE/estado_app y Home Assistant marca
// todas las entidades como no disponibles al momento.
static void availability_thread() {
  while (true) {
    AppConfig cfg = cfg_snapshot();
    string topic = cfg.mqtt_topic_base + "/estado_app";
    int fd = mqtt_open(cfg, "pylontech_monitor_estado", topic, "offline", 60);
    if (fd < 0) {
      this_thread::sleep_for(chrono::seconds(15));
      continue;
    }
    string current;
    while (true) {
      string want = service_healthy() ? "online" : "offline";
      if (want != current) {
        if (!mqtt_send_publish(fd, topic, want, true, true)) break;
        if (!current.empty() || want == "offline")
          log_message(want == "online" ? "✅ Servicio de nuevo en marcha (online)"
                                       : "❌ El ciclo de lectura no avanza: publicado offline");
        current = want;
      }
      bool changed = false;
      for (int k = 0; k < 20 && !changed; ++k) {
        this_thread::sleep_for(chrono::seconds(1));
        AppConfig now = cfg_snapshot();
        changed = now.mqtt_topic_base != cfg.mqtt_topic_base ||
                  now.mqtt_broker_ip != cfg.mqtt_broker_ip ||
                  now.mqtt_broker_port != cfg.mqtt_broker_port ||
                  now.mqtt_user != cfg.mqtt_user || now.mqtt_password != cfg.mqtt_password;
      }
      if (changed) {
        mqtt_close(fd); // desconexión limpia: no dispara el "offline"
        fd = -1;
        break;
      }
      const char ping[2] = {(char)0xC0, 0x00};
      unsigned char pong[2];
      if (send(fd, ping, 2, MSG_NOSIGNAL) != 2 || !mqtt_recv_exact(fd, pong, 2) ||
          pong[0] != 0xD0)
        break;
    }
    if (fd >= 0) close(fd);
    this_thread::sleep_for(chrono::seconds(5));
  }
}

int main() {
  signal(SIGPIPE, SIG_IGN); // un corte brusco de una conexión no debe cerrar el programa
  log_message("🔋 Iniciando monitor de baterías Pylontech v" APP_VERSION "...");

  // Configuración y usuarios ANTES de abrir la web
  load_config();
  auth::load_users();
  g_last_loop = time(nullptr);

  // === INICIAR SERVIDOR WEB ===
  mg_log_set(MG_LL_ERROR); // sin el registro de depuración de Mongoose
  struct mg_mgr mgr;
  mg_mgr_init(&mgr);
  mg_http_listen(&mgr, "http://0.0.0.0:61616", fn, NULL);
  thread web_thread([&mgr]() {
    log_message("🌐 Servidor web iniciado en http://0.0.0.0:61616");
    while (true) {
      mg_mgr_poll(&mgr, 1000);
    }
  });
  web_thread.detach();
  thread(availability_thread).detach();

  resize_batteries(g_config.num_batteries);
  size_t rr = 0; // turno rotatorio para el detalle de celdas
  auto last_pub = chrono::steady_clock::now() - chrono::hours(1);

  while (true) {
    auto cycle_start = chrono::steady_clock::now();
    load_config(false);
    if ((int)g_batteries.size() != g_config.num_batteries)
      resize_batteries(g_config.num_batteries);
    maybe_publish_discovery();
    cycles_phase(); // solo consulta las que lo necesitan; nunca bloquea

    // Ciclo de lectura con duración REAL (no estimada) de delay_between_cycle_battery minutos
    while (chrono::steady_clock::now() - cycle_start <
           chrono::minutes(g_config.delay_between_cycle_battery)) {
      int before = g_config.num_batteries;
      load_config(false);
      maybe_publish_discovery();
      if (g_config.num_batteries != before) {
        log_message("🔧 Nº de baterías cambiado a " + to_string(g_config.num_batteries));
        resize_batteries(g_config.num_batteries);
        break; // el bucle exterior lee los ciclos de las nuevas
      }
      int n = g_config.num_batteries;

      // 1) "pwr": datos del BMS de TODAS las baterías en una sola orden
      auto rows = parse_pwr_reply(console_command("pwr", 8000));
      if (rows.empty()) log_message("⚠️ Lectura pwr fallida (sin respuesta válida)");
      else g_last_pwr_ok = time(nullptr);
      for (int k = 0; k < n; ++k) {
        auto &b = g_batteries[k];
        auto it = rows.find(k + 1);
        if (it != rows.end() && it->second.present) {
          if (b.comm_fails >= g_config.comm_alarm_failures)
            log_message("✅ Batería " + to_string(k + 1) + ": comunicación recuperada");
          b.pwr = it->second;
          b.pwr_ok = true;
          b.comm_fails = 0;
        } else {
          b.comm_fails++;
          if (!rows.empty())
            log_message("⚠️ Batería " + to_string(k + 1) + ": sin datos en pwr (fallo " +
                        to_string(b.comm_fails) + ")");
          // Con el fallo confirmado se deja de usar su último dato
          if (b.comm_fails >= g_config.comm_alarm_failures) b.pwr_ok = false;
        }
      }
      this_thread::sleep_for(chrono::milliseconds(g_config.delay_between_batteries));

      // 2) "bat N": detalle de celdas de cells_per_cycle baterías, por turnos
      int nb = std::min(g_config.cells_per_cycle, n);
      for (int j = 0; j < nb; ++j) {
        int k = (int)(rr++ % n);
        auto cells = parse_bat_reply(console_command("bat " + to_string(k + 1), 5000));
        if ((int)cells.size() == 15) {
          g_batteries[k].cells = cells;
          g_batteries[k].cells_time = time(nullptr);
        } else {
          log_message("⚠️ Batería " + to_string(k + 1) + ": detalle de celdas no válido (" +
                      to_string(cells.size()) + "/15)");
        }
        publish_raw_battery(k, true);
        this_thread::sleep_for(chrono::milliseconds(g_config.delay_between_batteries));
      }

      // 3) Totales: la web en cada ciclo; MQTT cada mqtt_publish_interval_s
      bool pub = chrono::steady_clock::now() - last_pub >=
                 chrono::seconds(g_config.mqtt_publish_interval_s);
      update_totals(pub);
      if (pub) {
        last_pub = chrono::steady_clock::now();
        mqtt_publish(topic_of("estado_app"), "online", true);
      }
      g_last_loop = time(nullptr);
    }
  }
  return 0;
}
