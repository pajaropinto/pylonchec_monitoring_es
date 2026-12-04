// Usuarios, contraseñas y sesiones del entorno web.
// - Contraseñas guardadas con PBKDF2-HMAC-SHA256 (sal aleatoria por usuario).
// - Usuarios en config/users.json; si no existe se crea admin/admin.
// - Sesiones en memoria (se pierden al reiniciar el contenedor).
#pragma once
#include "json.hpp"
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace auth {

using json = nlohmann::json;
using std::string;
using std::vector;

// ---------------------------------------------------------------- SHA-256
inline const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

struct Sha256 {
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  uint8_t buf[64];
  size_t n = 0;
  uint64_t total = 0;

  void block(const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
      w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
             (uint32_t)p[4 * i + 2] << 8 | (uint32_t)p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
      uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5],
             g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
      uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      uint32_t ch = (e & f) ^ (~e & g);
      uint32_t t1 = hh + S1 + ch + K256[i] + w[i];
      uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t t2 = S0 + mj;
      hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }

  void update(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    total += len;
    while (len > 0) {
      size_t take = 64 - n < len ? 64 - n : len;
      memcpy(buf + n, p, take);
      n += take; p += take; len -= take;
      if (n == 64) { block(buf); n = 0; }
    }
  }

  string final() {
    uint64_t bits = total * 8;
    uint8_t pad = 0x80;
    update(&pad, 1);
    uint8_t zero = 0;
    while (n != 56) update(&zero, 1);
    uint8_t lenb[8];
    for (int i = 0; i < 8; i++) lenb[i] = (uint8_t)(bits >> (56 - 8 * i));
    update(lenb, 8);
    string out(32, '\0');
    for (int i = 0; i < 8; i++)
      for (int j = 0; j < 4; j++) out[4 * i + j] = (char)(h[i] >> (24 - 8 * j));
    return out;
  }
};

inline string sha256(const string &s) {
  Sha256 c;
  c.update(s.data(), s.size());
  return c.final();
}

inline string hmac_sha256(const string &key_in, const string &msg) {
  string key = key_in.size() > 64 ? sha256(key_in) : key_in;
  key.resize(64, '\0');
  string ipad(64, 0), opad(64, 0);
  for (int i = 0; i < 64; i++) {
    ipad[i] = key[i] ^ 0x36;
    opad[i] = key[i] ^ 0x5c;
  }
  return sha256(opad + sha256(ipad + msg));
}

// PBKDF2-HMAC-SHA256, una sola salida de 32 bytes
inline string pbkdf2(const string &pw, const string &salt, int iters) {
  string u = hmac_sha256(pw, salt + string("\0\0\0\1", 4));
  string t = u;
  for (int i = 1; i < iters; i++) {
    u = hmac_sha256(pw, u);
    for (int j = 0; j < 32; j++) t[j] ^= u[j];
  }
  return t;
}

inline string to_hex(const string &s) {
  static const char *d = "0123456789abcdef";
  string o;
  for (unsigned char c : s) { o += d[c >> 4]; o += d[c & 15]; }
  return o;
}

inline string random_hex(size_t nbytes) {
  string r(nbytes, '\0');
  FILE *f = fopen("/dev/urandom", "rb");
  if (!f || fread(&r[0], 1, nbytes, f) != nbytes) {
    if (f) fclose(f);
    throw std::runtime_error("no se pudo leer /dev/urandom");
  }
  fclose(f);
  return to_hex(r);
}

inline bool const_eq(const string &a, const string &b) {
  if (a.size() != b.size()) return false;
  unsigned char d = 0;
  for (size_t i = 0; i < a.size(); i++) d |= a[i] ^ b[i];
  return d == 0;
}

// ---------------------------------------------------------------- usuarios
struct User {
  string name, role, salt, hash;
  int iters = 60000;
};

inline std::mutex g_mx;
inline vector<User> g_users;
inline const char *USERS_FILE = "config/users.json";

inline void make_hash(User &u, const string &pw) {
  u.iters = 60000;
  u.salt = random_hex(16);
  u.hash = to_hex(pbkdf2(pw, u.salt, u.iters));
}

inline bool check_pw(const User &u, const string &pw) {
  return const_eq(to_hex(pbkdf2(pw, u.salt, u.iters)), u.hash);
}

inline bool valid_name(const string &n) {
  if (n.empty() || n.size() > 32) return false;
  for (char c : n)
    if (!isalnum((unsigned char)c) && c != '_' && c != '.' && c != '-')
      return false;
  return true;
}

inline bool valid_role(const string &r) { return r == "admin" || r == "user"; }

// Debe llamarse con g_mx tomado
inline void save_users_locked() {
  json arr = json::array();
  for (auto &u : g_users)
    arr.push_back({{"username", u.name}, {"role", u.role}, {"salt", u.salt},
                   {"hash", u.hash}, {"iterations", u.iters}});
  std::filesystem::create_directories("config");
  string tmp = string(USERS_FILE) + ".tmp";
  {
    std::ofstream f(tmp);
    f << json({{"users", arr}}).dump(2) << std::endl;
  }
  chmod(tmp.c_str(), 0600);
  std::filesystem::rename(tmp, USERS_FILE);
}

inline void load_users() {
  std::lock_guard<std::mutex> lk(g_mx);
  g_users.clear();
  try {
    if (std::filesystem::exists(USERS_FILE)) {
      std::ifstream f(USERS_FILE);
      json j;
      f >> j;
      for (auto &e : j.at("users")) {
        User u;
        u.name = e.at("username").get<string>();
        u.role = e.at("role").get<string>();
        u.salt = e.at("salt").get<string>();
        u.hash = e.at("hash").get<string>();
        u.iters = e.value("iterations", 60000);
        if (valid_name(u.name) && valid_role(u.role)) g_users.push_back(u);
      }
    }
  } catch (...) {
    g_users.clear();
  }
  if (g_users.empty()) {
    // Primer arranque (o fichero ausente/ilegible): usuario por defecto
    User u;
    u.name = "admin";
    u.role = "admin";
    make_hash(u, "admin");
    g_users.push_back(u);
    save_users_locked();
  }
}

inline int admins_locked() {
  int n = 0;
  for (auto &u : g_users) n += (u.role == "admin");
  return n;
}

inline bool find_locked(const string &name, User *out = nullptr) {
  for (auto &u : g_users)
    if (u.name == name) { if (out) *out = u; return true; }
  return false;
}

inline bool get_user(const string &name, User *out) {
  std::lock_guard<std::mutex> lk(g_mx);
  return find_locked(name, out);
}

inline json list_users() {
  std::lock_guard<std::mutex> lk(g_mx);
  json arr = json::array();
  for (auto &u : g_users) arr.push_back({{"username", u.name}, {"role", u.role}});
  return arr;
}

// ¿sigue admin/admin sin cambiar?
inline bool default_admin_password() {
  std::lock_guard<std::mutex> lk(g_mx);
  User u;
  return find_locked("admin", &u) && check_pw(u, "admin");
}

// Crea o modifica. password vacío al modificar = no cambiarla.
// Devuelve "" si OK o el mensaje de error.
inline string upsert_user(const string &name, const string &role,
                          const string &pw) {
  if (!valid_name(name))
    return "Nombre no válido (1-32 caracteres: letras, números, _ . -)";
  if (!valid_role(role)) return "Categoría no válida (user o admin)";
  std::lock_guard<std::mutex> lk(g_mx);
  User *cur = nullptr;
  for (auto &u : g_users)
    if (u.name == name) cur = &u;
  if (!cur) {
    if (pw.size() < 4) return "La contraseña debe tener al menos 4 caracteres";
    if (g_users.size() >= 50) return "Demasiados usuarios";
    User u;
    u.name = name;
    u.role = role;
    make_hash(u, pw);
    g_users.push_back(u);
  } else {
    if (cur->role == "admin" && role != "admin" && admins_locked() <= 1)
      return "Debe quedar al menos un administrador";
    if (!pw.empty() && pw.size() < 4)
      return "La contraseña debe tener al menos 4 caracteres";
    cur->role = role;
    if (!pw.empty()) make_hash(*cur, pw);
  }
  save_users_locked();
  return "";
}

inline string delete_user(const string &name) {
  std::lock_guard<std::mutex> lk(g_mx);
  for (size_t i = 0; i < g_users.size(); i++) {
    if (g_users[i].name != name) continue;
    if (g_users[i].role == "admin" && admins_locked() <= 1)
      return "Debe quedar al menos un administrador";
    g_users.erase(g_users.begin() + i);
    save_users_locked();
    return "";
  }
  return "El usuario no existe";
}

inline string change_own_password(const string &name, const string &old_pw,
                                  const string &new_pw) {
  if (new_pw.size() < 4) return "La contraseña debe tener al menos 4 caracteres";
  std::lock_guard<std::mutex> lk(g_mx);
  for (auto &u : g_users) {
    if (u.name != name) continue;
    if (!check_pw(u, old_pw)) return "La contraseña actual no es correcta";
    make_hash(u, new_pw);
    save_users_locked();
    return "";
  }
  return "El usuario no existe";
}

// ---------------------------------------------------------------- sesiones
struct Session { string user; time_t expires; };
inline std::map<string, Session> g_sessions;
inline const int SESSION_SECONDS = 8 * 3600;

struct Throttle { int fails = 0; time_t locked_until = 0; };
inline std::map<string, Throttle> g_throttle;

// Devuelve "" si OK o el error. En OK, token con la sesión nueva.
inline string login(const string &name, const string &pw, string &token_out,
                    int &http_code) {
  std::lock_guard<std::mutex> lk(g_mx);
  time_t now = time(nullptr);
  Throttle &t = g_throttle[name.substr(0, 64)];
  if (t.locked_until > now) {
    http_code = 429;
    return "Demasiados intentos fallidos. Espera unos segundos.";
  }
  User u;
  bool ok = find_locked(name, &u);
  // Se calcula siempre el hash para no revelar si el usuario existe por tiempo
  bool pw_ok = ok ? check_pw(u, pw) : (check_pw(User{"", "", "00", "", 60000}, pw), false);
  if (!ok || !pw_ok) {
    if (++t.fails >= 5) { t.locked_until = now + 30; t.fails = 0; }
    http_code = 401;
    return "Usuario o contraseña incorrectos";
  }
  t.fails = 0;
  for (auto it = g_sessions.begin(); it != g_sessions.end();)
    it = (it->second.expires < now) ? g_sessions.erase(it) : std::next(it);
  token_out = random_hex(32);
  g_sessions[token_out] = {name, now + SESSION_SECONDS};
  http_code = 200;
  return "";
}

// Usuario de la sesión (renueva su caducidad) o "" si no es válida
inline string session_user(const string &token) {
  if (token.empty()) return "";
  std::lock_guard<std::mutex> lk(g_mx);
  auto it = g_sessions.find(token);
  if (it == g_sessions.end()) return "";
  time_t now = time(nullptr);
  if (it->second.expires < now || !find_locked(it->second.user)) {
    g_sessions.erase(it);
    return "";
  }
  it->second.expires = now + SESSION_SECONDS;
  return it->second.user;
}

inline void logout(const string &token) {
  std::lock_guard<std::mutex> lk(g_mx);
  g_sessions.erase(token);
}

inline void drop_sessions_of(const string &name) {
  std::lock_guard<std::mutex> lk(g_mx);
  for (auto it = g_sessions.begin(); it != g_sessions.end();)
    it = (it->second.user == name) ? g_sessions.erase(it) : std::next(it);
}

} // namespace auth
