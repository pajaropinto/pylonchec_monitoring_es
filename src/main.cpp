#include "json.hpp"
#include "auth.hpp"
#include "version.hpp"
#include <arpa/inet.h>
#include <chrono>
#include <algorithm>
#include <mutex>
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

struct BatteryData {
  int id = 0;
  vector<json> cells;
  int cycle_count = -1;  // -1 = aún sin valor verificado
  int comm_fails = 0;    // lecturas "bat" fallidas seguidas
  bool had_cell_alarm = false; // se publicó una alarma de celda que aún no se ha limpiado
};
vector<BatteryData> g_batteries;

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
  string mqtt_user = "";
  string mqtt_password = "";
};
AppConfig g_config;

void log_message(const string &msg) { cout << msg << endl; }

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
                          {"mqtt_user", ""},
                          {"mqtt_password", ""}};
      fs::create_directories("config");
      ofstream f("config/app_config.json");
      f << default_cfg.dump(4) << endl;
    }

    ifstream f("config/app_config.json");
    json j;
    f >> j;

    g_config.num_batteries = std::clamp(j.value("num_batteries", 15), 1, 16);
    g_config.delay_between_batteries =
        std::max(100, j.value("delay_between_batteries", 2000));
    g_config.delay_between_cycle_battery =
        std::max(1, j.value("delay_between_cycle_battery", 5));
    g_config.battery_tcp_ip = j.value("battery_tcp_ip", "10.0.0.234");
    g_config.battery_tcp_port = j.value("battery_tcp_port", 10034);
    g_config.mqtt_broker_ip = j.value("mqtt_broker_ip", "10.0.0.250");
    g_config.mqtt_broker_port = j.value("mqtt_broker_port", 1883);
    g_config.mqtt_topic_base = j.value("mqtt_topic_base", "homeassistant/pylon");
    if (!valid_topic(g_config.mqtt_topic_base)) {
      log_message("⚠️ mqtt_topic_base no válido; se usa homeassistant/pylon");
      g_config.mqtt_topic_base = "homeassistant/pylon";
    }
    g_config.mqtt_discovery = j.value("mqtt_discovery", true);
    g_config.mqtt_discovery_prefix = j.value("mqtt_discovery_prefix", "homeassistant");
    if (!valid_topic(g_config.mqtt_discovery_prefix)) {
      log_message("⚠️ mqtt_discovery_prefix no válido; se usa homeassistant");
      g_config.mqtt_discovery_prefix = "homeassistant";
    }
    g_config.mqtt_discovery_celdas = j.value("mqtt_discovery_celdas", false);
    g_config.soc_alarm_threshold =
        std::clamp(j.value("soc_alarm_threshold", 5.0), 0.0, 100.0);
    g_config.cycles_interval_hours =
        std::clamp(j.value("cycles_interval_hours", 12), 1, 168);
    g_config.comm_alarm_failures =
        std::clamp(j.value("comm_alarm_failures", 3), 1, 20);
    g_config.mqtt_user = j.value("mqtt_user", "");
    g_config.mqtt_password = j.value("mqtt_password", "");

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
  for (const char *k : {"mqtt_discovery", "mqtt_discovery_celdas"}) {
    if (j.contains(k) && !j[k].is_boolean()) return string(k) + " debe ser verdadero/falso";
  }
  if (j.contains("mqtt_user") && !j["mqtt_user"].is_string())
    return "mqtt_user debe ser texto";
  return "";
}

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
                           {"comm_alarm_failures", 3}};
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
          ofstream f("config/app_config.json");
          f << j.dump(4) << endl;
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
  mg_http_serve_opts opts = {0};
  mg_http_serve_file(c, hm, filepath.c_str(), &opts);
}

string send_battery_command(const string &cmd) {
  int sockfd = socket(AF_INET, SOCK_STREAM, 0);
  if (sockfd < 0)
    return "";

  struct sockaddr_in serv_addr;
  memset(&serv_addr, 0, sizeof(serv_addr));
  serv_addr.sin_family = AF_INET;
  serv_addr.sin_port = htons(g_config.battery_tcp_port);
  if (inet_pton(AF_INET, g_config.battery_tcp_ip.c_str(),
                &serv_addr.sin_addr) <= 0) {
    close(sockfd);
    return "";
  }

  int flags = fcntl(sockfd, F_GETFL, 0);
  fcntl(sockfd, F_SETFL, flags | O_NONBLOCK);
  int res = connect(sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr));
  if (res < 0) {
    if (errno == EINPROGRESS) {
      fd_set write_fds;
      FD_ZERO(&write_fds);
      FD_SET(sockfd, &write_fds);
      struct timeval tv;
      tv.tv_sec = 5;
      tv.tv_usec = 0;
      res = select(sockfd + 1, nullptr, &write_fds, nullptr, &tv);
      if (res <= 0) {
        close(sockfd);
        return "";
      }
      int so_error;
      socklen_t len = sizeof(so_error);
      getsockopt(sockfd, SOL_SOCKET, SO_ERROR, &so_error, &len);
      if (so_error != 0) {
        close(sockfd);
        return "";
      }
    } else {
      close(sockfd);
      return "";
    }
  }
  fcntl(sockfd, F_SETFL, flags);

  string full_cmd = cmd + "\r";
  if (send(sockfd, full_cmd.c_str(), full_cmd.length(), 0) <= 0) {
    close(sockfd);
    return "";
  }

  string response;
  char buffer[1024];
  fd_set read_fds;
  struct timeval timeout;

  while (true) {
    FD_ZERO(&read_fds);
    FD_SET(sockfd, &read_fds);
    timeout.tv_sec = 1;
    timeout.tv_usec = 0;

    int activity = select(sockfd + 1, &read_fds, nullptr, nullptr, &timeout);
    if (activity <= 0)
      break;

    ssize_t bytes = recv(sockfd, buffer, sizeof(buffer) - 1, 0);
    if (bytes <= 0)
      break;

    buffer[bytes] = '\0';
    response += string(buffer, bytes);
  }

  close(sockfd);

  while (!response.empty() &&
         (response.back() == '\n' || response.back() == '\r')) {
    response.pop_back();
  }

  return response;
}

bool is_valid_cycle_count(int cycles) {
  if (cycles < 0)
    return false;
  if (cycles > 100000)
    return false;
  return true;
}

int parse_stat_response(const string &resp) {
  size_t pos = resp.find("CYCLE Times");
  if (pos != string::npos) {
    size_t colon = resp.find(':', pos);
    if (colon != string::npos) {
      string num_part = resp.substr(colon + 1);
      size_t start = num_part.find_first_not_of(" \t");
      if (start != string::npos) {
        num_part = num_part.substr(start);
        string clean_num;
        for (char c : num_part) {
          if (isdigit(c)) {
            clean_num += c;
          } else {
            break;
          }
        }
        if (!clean_num.empty()) {
          try {
            int value = stoi(clean_num);
            if (is_valid_cycle_count(value)) {
              return value;
            }
          } catch (...) {
            // stoi falló
          }
        }
      }
    }
  }
  return -1;
}

json parse_bat_table_to_flat_json(const string &resp) {
  json result;
  istringstream iss(resp);
  string line;

  while (getline(iss, line)) {
    if (line.empty())
      continue;
    if (!isdigit(line[0]))
      continue;

    string cleaned;
    bool in_space = false;
    for (char c : line) {
      if (c == ' ') {
        if (!in_space) {
          cleaned += ' ';
          in_space = true;
        }
      } else {
        cleaned += c;
        in_space = false;
      }
    }

    vector<string> fields;
    istringstream field_stream(cleaned);
    string field;
    while (field_stream >> field) {
      fields.push_back(field);
    }

    if (fields.size() < 11)
      continue;

    try {
      int cell_num = stoi(fields[0]);
      if (cell_num < 0 || cell_num > 14)
        continue;

      string suffix = "_" + to_string(cell_num);

      double voltage = stod(fields[1]) / 1000.0;
      double current = stod(fields[2]) / 1000.0;
      double temperature = stod(fields[3]) / 1000.0;
      string state = fields[4];
      string state_voltage = fields[5];
      string state_current = fields[6];
      string state_temperature = fields[7];

      string soc_str = fields[8];
      if (!soc_str.empty() && soc_str.back() == '%') {
        soc_str.pop_back();
      }
      double soc = stod(soc_str);

      long coulomb_mah = 0;
      if (!fields[9].empty() && isdigit(fields[9][0])) {
        coulomb_mah = stol(fields[9]);
      }
      bool balance = (fields[10] == "Y");

      result["numero_celda" + suffix] = cell_num;
      result["voltage" + suffix] = voltage;
      result["corriente" + suffix] = current;
      result["temperatura" + suffix] = temperature;
      result["estado" + suffix] = state;
      result["estado_voltage" + suffix] = state_voltage;
      result["estado_corriente" + suffix] = state_current;
      result["estado_temperatura" + suffix] = state_temperature;
      result["soc" + suffix] = soc;
      result["coulomb" + suffix] = coulomb_mah / 1000.0;
      result["balance" + suffix] = balance;

    } catch (...) {
      continue;
    }
  }

  return result;
}

vector<json> flat_json_to_cells(const json &flat) {
  vector<json> cells;
  for (int i = 0; i <= 14; ++i) {
    string prefix = "_" + to_string(i);
    if (flat.contains("numero_celda" + prefix)) {
      json cell;
      cell["numero_celda"] = flat["numero_celda" + prefix];
      cell["voltage"] = flat["voltage" + prefix];
      cell["corriente"] = flat["corriente" + prefix];
      cell["temperatura"] = flat["temperatura" + prefix];
      cell["estado"] = flat["estado" + prefix];
      cell["estado_voltage"] = flat["estado_voltage" + prefix];
      cell["estado_corriente"] = flat["estado_corriente" + prefix];
      cell["estado_temperatura"] = flat["estado_temperatura" + prefix];
      cell["soc"] = flat["soc" + prefix];
      cell["coulomb"] = flat["coulomb" + prefix];
      cell["balance"] = flat["balance" + prefix];
      cells.push_back(cell);
    }
  }
  return cells;
}

// === CLIENTE MQTT NATIVO (3.1.1, QoS 0) ===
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

// qos1 = true: espera la confirmación (PUBACK) del broker; se usa para el
// descubrimiento de Home Assistant, donde no se puede perder ningún mensaje.
bool mqtt_publish(const string &topic, const string &payload,
                  bool retain = false, bool qos1 = false) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0)
    return false;

  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons(g_config.mqtt_broker_port);
  if (inet_pton(AF_INET, g_config.mqtt_broker_ip.c_str(), &addr.sin_addr) <=
      0) {
    close(fd);
    return false;
  }

  // Conexión con límite de 5 s
  int flags = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  int res = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
  if (res < 0) {
    if (errno != EINPROGRESS) {
      close(fd);
      return false;
    }
    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(fd, &wfds);
    struct timeval tv = {5, 0};
    if (select(fd + 1, nullptr, &wfds, nullptr, &tv) <= 0) {
      close(fd);
      return false;
    }
    int so_error = 0;
    socklen_t len = sizeof(so_error);
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &len);
    if (so_error != 0) {
      close(fd);
      return false;
    }
  }
  fcntl(fd, F_SETFL, flags);
  struct timeval io_to = {5, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &io_to, sizeof(io_to));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &io_to, sizeof(io_to));

  // CONNECT
  bool use_auth = !g_config.mqtt_user.empty();
  string vh;
  mqtt_put_str(vh, "MQTT");
  vh += (char)0x04; // nivel de protocolo 3.1.1
  unsigned char cflags = 0x02; // clean session
  if (use_auth) {
    cflags |= 0x80;
    if (!g_config.mqtt_password.empty())
      cflags |= 0x40;
  }
  vh += (char)cflags;
  vh += (char)0x00;
  vh += (char)0x3C; // keepalive 60 s
  string pl;
  mqtt_put_str(pl, "pylontech_monitor");
  if (use_auth) {
    mqtt_put_str(pl, g_config.mqtt_user);
    if (!g_config.mqtt_password.empty())
      mqtt_put_str(pl, g_config.mqtt_password);
  }
  string pkt;
  pkt += (char)0x10;
  mqtt_put_len(pkt, vh.size() + pl.size());
  pkt += vh;
  pkt += pl;

  // PUBLISH (QoS 0 o 1) + DISCONNECT
  string body;
  mqtt_put_str(body, topic);
  if (qos1) {
    body += (char)0x00; // identificador de paquete 1
    body += (char)0x01;
  }
  body += payload;
  pkt += (char)((qos1 ? 0x32 : 0x30) | (retain ? 0x01 : 0x00));
  mqtt_put_len(pkt, body.size());
  pkt += body;
  size_t publish_end = pkt.size();
  pkt += (char)0xE0;
  pkt += (char)0x00;

  // Se envía CONNECT y se espera CONNACK antes del resto
  size_t connect_len = 1 + 0;
  {
    string tmp;
    mqtt_put_len(tmp, vh.size() + pl.size());
    connect_len = 1 + tmp.size() + vh.size() + pl.size();
  }
  bool ok = send(fd, pkt.data(), connect_len, MSG_NOSIGNAL) ==
            (ssize_t)connect_len;
  unsigned char ack[4];
  if (ok)
    ok = mqtt_recv_exact(fd, ack, 4) && ack[0] == 0x20 && ack[3] == 0x00;
  if (ok) {
    size_t rest = publish_end - connect_len;
    ok = send(fd, pkt.data() + connect_len, rest, MSG_NOSIGNAL) ==
         (ssize_t)rest;
  }
  if (ok && qos1) {
    unsigned char pub_ack[4];
    ok = mqtt_recv_exact(fd, pub_ack, 4) && pub_ack[0] == 0x40 &&
         pub_ack[1] == 0x02 && pub_ack[2] == 0x00 && pub_ack[3] == 0x01;
  }
  if (ok) {
    string bye;
    bye += (char)0xE0;
    bye += (char)0x00;
    send(fd, bye.data(), bye.size(), MSG_NOSIGNAL);
  }
  close(fd);
  return ok;
}

// === ALARMAS Y PUBLICACIÓN ===
static string alarm_text(bool alarm) { return alarm ? "ALARMA" : "OK"; }
static string topic_of(const string &suffix) {
  return g_config.mqtt_topic_base + "/" + suffix;
}
static string bat_id_str(int id) { return (id < 10 ? "0" : "") + to_string(id); }

struct BatAlarms {
  bool v = false, i = false, t = false, s = false;
  bool any() const { return v || i || t || s; }
};

// SOC de cada batería frente a la MEDIANA de todas (no se deja arrastrar por
// una batería desviada): desviación en puntos de SOC y alarma si supera el
// umbral configurado (soc_alarm_threshold).
struct SocInfo {
  double avg = 0, max_abs = 0;
  vector<double> dev;
  vector<bool> alarm;
  bool any = false;
};
static SocInfo soc_info() {
  SocInfo r;
  int n = (int)g_batteries.size();
  r.dev.assign(n, 0.0);
  r.alarm.assign(n, false);
  vector<double> socs(n, 0.0);
  vector<bool> has(n, false);
  vector<double> valid;
  int cnt = 0;
  for (int i = 0; i < n; ++i) {
    const auto &cells = g_batteries[i].cells;
    if (cells.empty()) continue;
    double s = 0;
    for (const auto &c : cells) s += c["soc"].get<double>();
    socs[i] = s / cells.size();
    has[i] = true;
    valid.push_back(socs[i]);
    cnt++;
  }
  if (cnt == 0) return r;
  std::sort(valid.begin(), valid.end());
  r.avg = (cnt % 2 == 1) ? valid[cnt / 2]
                         : (valid[cnt / 2 - 1] + valid[cnt / 2]) / 2.0; // mediana
  for (int i = 0; i < n; ++i) {
    if (!has[i]) continue;
    r.dev[i] = socs[i] - r.avg;
    r.max_abs = std::max(r.max_abs, std::fabs(r.dev[i]));
    if (cnt >= 2 && std::fabs(r.dev[i]) > g_config.soc_alarm_threshold) {
      r.alarm[i] = true;
      r.any = true;
    }
  }
  return r;
}
// Una batería está en alarma de un tipo si alguna de sus celdas lo está
static BatAlarms battery_alarms(const BatteryData &bat) {
  BatAlarms a;
  for (const auto &cell : bat.cells) {
    if (cell["estado_voltage"].get<string>() != "Normal") a.v = true;
    if (cell["estado_corriente"].get<string>() != "Normal") a.i = true;
    if (cell["estado_temperatura"].get<string>() != "Normal") a.t = true;
  }
  return a;
}

void publish_raw_battery(int battery_index) {
  if (battery_index >= (int)g_batteries.size())
    return;
  auto &bat = g_batteries[battery_index];
  if (bat.cells.empty()) {
    // Sin datos (sin comunicación): la web no debe mostrar valores antiguos
    live_set_bat("raw", "bat" + bat_id_str(bat.id), json::object());
    live_set_bat("cell_alarms", "bat" + bat_id_str(bat.id),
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
    if (cell["estado_voltage"].get<string>() != "Normal")
      c["voltage"] = {{"estado", cell["estado_voltage"]}, {"valor", cell["voltage"]}};
    if (cell["estado_corriente"].get<string>() != "Normal")
      c["corriente"] = {{"estado", cell["estado_corriente"]}, {"valor", cell["corriente"]}};
    if (cell["estado_temperatura"].get<string>() != "Normal")
      c["temperatura"] = {{"estado", cell["estado_temperatura"]}, {"valor", cell["temperatura"]}};
    if (!c.empty()) cells_in_alarm[to_string(num)] = c;
  }

  string bat_id = bat_id_str(bat.id);
  live_set_bat("raw", "bat" + bat_id, celdas);
  live_set_bat("cell_alarms", "bat" + bat_id,
               json{{"num_celdas", (int)cells_in_alarm.size()},
                    {"celdas", cells_in_alarm}});
  string topic = topic_of("bat" + bat_id);
  bool result = mqtt_publish(topic, celdas.dump());
  if (result) {
    log_message("✅ MQTT: " + topic);
  } else {
    log_message("❌ MQTT error: " + topic);
  }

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

static bool comm_alarm_of(const BatteryData &bat) {
  return bat.comm_fails >= g_config.comm_alarm_failures;
}

void publish_total_battery() {
  json total_msg;
  SocInfo si = soc_info();

  for (int i = 0; i < (int)g_batteries.size(); ++i) {
    const auto &bat = g_batteries[i];
    string key = "battery_" + to_string(bat.id);
    bool comm = comm_alarm_of(bat);
    json cyc = bat.cycle_count >= 0 ? json(bat.cycle_count) : json(nullptr);

    if (bat.cells.empty()) {
      // Batería sin datos: se publica igualmente con su alarma de comunicación
      total_msg[key] = {{"no_battery", bat.id},
                        {"voltage", nullptr},
                        {"corriente", nullptr},
                        {"temperatura", nullptr},
                        {"soc", nullptr},
                        {"potencia", nullptr},
                        {"energia", nullptr},
                        {"estado", "Sin comunicación"},
                        {"alarma_voltage", nullptr},
                        {"alarma_corriente", nullptr},
                        {"alarma_temperatura", nullptr},
                        {"alarma_soc", nullptr},
                        {"desviacion_soc", nullptr},
                        {"alarma_comunicacion", alarm_text(comm)},
                        {"fallos_comunicacion", bat.comm_fails},
                        {"coulomb", nullptr},
                        {"cycle", cyc}};
      continue;
    }

    double v_sum = 0, i_sum = 0, t_sum = 0, s_sum = 0;
    long coulomb_mah_total = 0;
    int n = bat.cells.size();

    for (const auto &cell : bat.cells) {
      v_sum += cell["voltage"].get<double>();
      i_sum += cell["corriente"].get<double>();
      t_sum += cell["temperatura"].get<double>();
      s_sum += cell["soc"].get<double>();
      coulomb_mah_total +=
          static_cast<long>(cell["coulomb"].get<double>() * 1000);
    }
    BatAlarms al = battery_alarms(bat);

    double avg_i = i_sum / n;
    string status = "Inactiva";
    if (avg_i > 0.1) {
      status = "Cargando";
    } else if (avg_i < -0.1) {
      status = "Descargando";
    }

    double voltage_total = round(v_sum * 100) / 100;
    double current_avg = round((i_sum / n) * 100) / 100;
    double temp_avg = round((t_sum / n) * 100) / 100;
    double soc_avg = round((s_sum / n) * 100) / 100;
    double coulomb_ah = coulomb_mah_total / 1000.0;
    double coulomb_rounded = round(coulomb_ah * 100) / 100;
    // Potencia (W, + = carga) y energía almacenada (kWh): tensión de la batería
    // por su corriente / por su capacidad restante. La capacidad restante de
    // un módulo es el valor "Coulomb" de UNA celda (todas repiten el mismo).
    double power_w = round(voltage_total * current_avg * 100) / 100;
    double module_ah = coulomb_ah / n;
    double energy_kwh = round(voltage_total * module_ah) / 1000.0;

    total_msg[key] = {{"no_battery", bat.id},
                      {"voltage", voltage_total},
                      {"corriente", current_avg},
                      {"temperatura", temp_avg},
                      {"soc", soc_avg},
                      {"potencia", power_w},
                      {"energia", energy_kwh},
                      {"estado", status},
                      {"alarma_voltage", alarm_text(al.v)},
                      {"alarma_corriente", alarm_text(al.i)},
                      {"alarma_temperatura", alarm_text(al.t)},
                      {"alarma_soc", alarm_text(si.alarm[i])},
                      {"desviacion_soc", round(si.dev[i] * 10) / 10},
                      {"alarma_comunicacion", alarm_text(comm)},
                      {"fallos_comunicacion", bat.comm_fails},
                      {"coulomb", coulomb_rounded},
                      {"cycle", cyc}};
  }

  live_set("batteries", total_msg);
  string topic = topic_of("total_battery");
  bool result = mqtt_publish(topic, total_msg.dump());
  if (result) {
    log_message("✅ MQTT TOTAL: " + topic);
  } else {
    log_message("❌ MQTT TOTAL error: " + topic);
  }
}

// Totales del sistema. Los valores medios (voltaje, temperatura, SOC) se
// calculan solo con las baterías que están comunicando; corriente y capacidad
// son la suma de ellas. Las alarmas (voltaje, corriente, temperatura, SOC)
// saltan si CUALQUIER batería con datos las tiene, y la alarma de
// comunicación si alguna batería no responde; la general reúne todas.
void publish_total_system() {
  SocInfo si = soc_info();
  double sys_voltage_sum = 0;
  double sys_current_sum = 0;
  double sys_temp_sum = 0;
  double sys_soc_sum = 0;
  long sys_coulomb_mah_total = 0;
  double sys_energy_wh = 0;
  BatAlarms sys_al;
  sys_al.s = si.any;
  int sys_cycle_max = -1;
  int valid_batteries = 0;
  int comm_batteries = 0;

  for (int i = 0; i < (int)g_batteries.size(); ++i) {
    const auto &bat = g_batteries[i];
    if (comm_alarm_of(bat)) comm_batteries++;
    if (bat.cycle_count > sys_cycle_max) sys_cycle_max = bat.cycle_count;
    if (bat.cells.empty())
      continue;

    double v_sum = 0, i_sum = 0, t_sum = 0, s_sum = 0;
    long coulomb_mah = 0;
    int n = bat.cells.size();

    for (const auto &cell : bat.cells) {
      v_sum += cell["voltage"].get<double>();
      i_sum += cell["corriente"].get<double>();
      t_sum += cell["temperatura"].get<double>();
      s_sum += cell["soc"].get<double>();
      coulomb_mah += static_cast<long>(cell["coulomb"].get<double>() * 1000);
    }
    BatAlarms al = battery_alarms(bat);

    // Energía almacenada de esta batería (Wh) = tensión x capacidad restante del módulo
    sys_energy_wh += v_sum * (coulomb_mah / 1000.0 / n);

    sys_voltage_sum += v_sum;
    sys_current_sum += i_sum / n;
    sys_temp_sum += t_sum / n;
    sys_soc_sum += s_sum / n;
    sys_coulomb_mah_total += coulomb_mah;

    sys_al.v = sys_al.v || al.v;
    sys_al.i = sys_al.i || al.i;
    sys_al.t = sys_al.t || al.t;

    valid_batteries++;
  }

  json cyc = sys_cycle_max >= 0 ? json(sys_cycle_max) : json(nullptr);
  bool comm_any = comm_batteries > 0;
  json total_system;

  if (valid_batteries == 0) {
    // Ninguna batería comunica
    total_system = {{"voltage", nullptr},
                    {"corriente", nullptr},
                    {"temperatura", nullptr},
                    {"soc", nullptr},
                    {"potencia", nullptr},
                    {"energia", nullptr},
                    {"estado", "Sin comunicación"},
                    {"alarma_voltage", nullptr},
                    {"alarma_corriente", nullptr},
                    {"alarma_temperatura", nullptr},
                    {"alarma_soc", nullptr},
                    {"alarma_comunicacion", alarm_text(comm_any)},
                    {"alarma_general", alarm_text(comm_any)},
                    {"desviacion_soc_max", nullptr},
                    {"baterias_activas", 0},
                    {"baterias_sin_comunicacion", comm_batteries},
                    {"coulomb", nullptr},
                    {"cycle", cyc}};
  } else {
    double sys_voltage_avg =
        round((sys_voltage_sum / valid_batteries) * 100) / 100;
    double sys_current_total = round(sys_current_sum * 100) / 100;
    double sys_temp_avg = round((sys_temp_sum / valid_batteries) * 100) / 100;
    double sys_soc_avg = round((sys_soc_sum / valid_batteries) * 100) / 100;
    double sys_coulomb_ah = sys_coulomb_mah_total / 1000.0;
    double sys_coulomb_rounded = round(sys_coulomb_ah * 100) / 100;

    string sys_status = "Inactiva";
    if (sys_current_total > 0.5) {
      sys_status = "Cargando";
    } else if (sys_current_total < -0.5) {
      sys_status = "Descargando";
    }

    total_system = {{"voltage", sys_voltage_avg},
                    {"corriente", sys_current_total},
                    {"temperatura", sys_temp_avg},
                    {"soc", sys_soc_avg},
                    {"potencia", round(sys_voltage_avg * sys_current_total * 100) / 100},
                    {"energia", round(sys_energy_wh) / 1000.0},
                    {"estado", sys_status},
                    {"alarma_voltage", alarm_text(sys_al.v)},
                    {"alarma_corriente", alarm_text(sys_al.i)},
                    {"alarma_temperatura", alarm_text(sys_al.t)},
                    {"alarma_soc", alarm_text(sys_al.s)},
                    {"alarma_comunicacion", alarm_text(comm_any)},
                    {"alarma_general", alarm_text(sys_al.any() || comm_any)},
                    {"desviacion_soc_max", round(si.max_abs * 10) / 10},
                    {"baterias_activas", valid_batteries},
                    {"baterias_sin_comunicacion", comm_batteries},
                    {"coulomb", sys_coulomb_rounded},
                    {"cycle", cyc}};
  }

  live_set("system", total_system);
  string topic = topic_of("total_system");
  bool result = mqtt_publish(topic, total_system.dump());
  if (result) {
    log_message("✅ MQTT SYSTEM: " + topic);
  } else {
    log_message("❌ MQTT SYSTEM error: " + topic);
  }
}

// === AUTODESCUBRIMIENTO DE HOME ASSISTANT ===
// Publica (con retención) la configuración de las entidades. Para las
// baterías que sobran (hasta 16) publica la configuración vacía, lo que
// elimina sus entidades en Home Assistant.
static const char *NODE = "pylontech_monitor";

static bool discovery_put(const string &component, const string &objid,
                          const json &cfg) {
  string topic = g_config.mqtt_discovery_prefix + "/" + component + "/" + NODE +
                 "/" + objid + "/config";
  string payload = cfg.is_null() ? "" : cfg.dump();
  for (int intento = 0; intento < 3; ++intento)
    if (mqtt_publish(topic, payload, true, true)) return true;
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
    {"coulomb", "Capacidad", "Ah", "", true},
    {"cycle", "Ciclos", "", "", true},
    {"estado", "Estado", "", "", false}};
struct DiscAlarm { const char *key, *name; };
static const DiscAlarm DISC_ALARMS[] = {
    {"alarma_voltage", "Alarma de voltaje"},
    {"alarma_corriente", "Alarma de corriente"},
    {"alarma_temperatura", "Alarma de temperatura"},
    {"alarma_soc", "Alarma de SOC"},
    {"alarma_comunicacion", "Alarma de comunicación"}};
static const DiscField DISC_BAT_EXTRA[] = {
    {"desviacion_soc", "Desviación de SOC", "%", "", true}};
static const DiscField DISC_SYS_EXTRA[] = {
    {"desviacion_soc_max", "Desviación máxima de SOC", "%", "", true},
    {"baterias_activas", "Baterías con comunicación", "", "", true},
    {"baterias_sin_comunicacion", "Baterías sin comunicación", "", "", true}};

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
    for (const auto &a : DISC_ALARMS)
      ok &= discovery_put(
          "binary_sensor", pre + a.key,
          active ? alarm_cfg(string(NODE) + "_" + pre + a.key, a.name, tb,
                             "{{ " + base + a.key + " | default(none) }}", dev)
                 : json(nullptr));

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

// Lee y verifica los ciclos de las baterías que lo necesitan (sin valor o con
// el valor más viejo que el intervalo). A lo sumo 3 consultas por batería.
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

  log_message("📊 Leyendo ciclos de " + to_string(due.size()) +
              " batería(s) (doble lectura para verificar)...");
  bool changed = false;
  for (int attempt = 0; attempt < 3 && !due.empty(); ++attempt) {
    vector<int> still;
    for (int id : due) {
      string resp = send_battery_command("stat " + to_string(id));
      int v = parse_stat_response(resp);
      CycleState &c = g_cyc[id - 1];
      if (v < 0) {
        c.cand = -1;
        still.push_back(id);
        log_message("⚠️ Batería " + to_string(id) + ": respuesta de ciclos no válida");
      } else if (v == c.cand) {
        c.value = v;
        c.verified = time(nullptr);
        c.cand = -1;
        changed = true;
        log_message("   Batería " + to_string(id) + ": ciclos = " + to_string(v) + " (verificado)");
      } else {
        c.cand = v;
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

int main() {
  log_message("🔋 Iniciando monitor de baterías Pylontech v" APP_VERSION "...");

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

  auth::load_users();
  load_config();
  g_batteries.resize(g_config.num_batteries);
  for (int i = 0; i < g_config.num_batteries; ++i) {
    g_batteries[i].id = i + 1;
    g_batteries[i].cycle_count = 0;
  }

  while (true) {
    load_config();
    if ((int)g_batteries.size() != g_config.num_batteries)
      resize_batteries(g_config.num_batteries);

    maybe_publish_discovery();
    cycles_phase(); // solo consulta las que lo necesitan; nunca bloquea

    int total_ms = g_config.delay_between_cycle_battery * 60 * 1000;
    int time_per_cycle =
        g_config.num_batteries * g_config.delay_between_batteries;
    int repetitions = max(1, total_ms / time_per_cycle);

    log_message("🔄 Ejecutando " + to_string(repetitions) +
                " ciclos de BAT...");

    for (int rep = 0; rep < repetitions; ++rep) {
      // Aplica enseguida los cambios de configuración (p. ej. nº de baterías)
      int before = g_config.num_batteries;
      load_config(false);
      maybe_publish_discovery();
      if (g_config.num_batteries != before) {
        log_message("🔧 Nº de baterías cambiado a " +
                    to_string(g_config.num_batteries));
        resize_batteries(g_config.num_batteries);
        break; // el bucle exterior lee los ciclos de las nuevas
      }
      for (int i = 1; i <= g_config.num_batteries; ++i) {
        string cmd_bat = "bat " + to_string(i);
        log_message("📡 Enviando: " + cmd_bat);
        string resp_bat = send_battery_command(cmd_bat);

        json bat_flat = parse_bat_table_to_flat_json(resp_bat);
        if (i - 1 < (int)g_batteries.size()) {
          auto &b = g_batteries[i - 1];
          vector<json> cells = flat_json_to_cells(bat_flat);
          if ((int)cells.size() == 15) {
            // Tabla completa: lectura correcta
            if (b.comm_fails > 0)
              log_message("✅ Batería " + to_string(i) + ": comunicación recuperada");
            b.cells = cells;
            b.comm_fails = 0;
          } else {
            // Sin respuesta o tabla incompleta
            b.comm_fails++;
            log_message("⚠️ Batería " + to_string(i) + ": lectura fallida (" +
                        to_string(cells.size()) + "/15 celdas), fallo " +
                        to_string(b.comm_fails));
            // Con el fallo confirmado se deja de usar su último dato en los
            // totales; antes se mantiene para no oscilar por un fallo suelto
            if (b.comm_fails >= g_config.comm_alarm_failures) b.cells.clear();
          }
        }

        publish_raw_battery(i - 1);

        this_thread::sleep_for(
            chrono::milliseconds(g_config.delay_between_batteries));
      }

      publish_total_battery();
      publish_total_system();
    }

    log_message("🔚 Ciclo completo finalizado. Reiniciando...");
  }

  return 0;
}