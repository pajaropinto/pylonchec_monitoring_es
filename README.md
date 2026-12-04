# Monitor Pylontech (ES) — versión 4.2

Monitorización de **baterías de litio de baja tensión Pylontech** (US2000/US3000/US5000 y similares) a través de su **puerto de consola**, con publicación en **MQTT**, **autodescubrimiento de Home Assistant** y una **web propia con control de usuarios**. Incluye `/api/health` (sin sesión; lo usa el HEALTHCHECK de Docker y da 503 si el ciclo de lectura se para). Todo en un único contenedor Docker pequeño (Alpine + C++, ~35 MB), para **x86-64 y ARM64** (Raspberry Pi), sin dependencias externas salvo el broker MQTT y el conversor de las baterías.

## Qué hace

1. **Lee** las baterías por la consola, a través de un conversor TCP/serie, con comandos de solo lectura: `stat N` (ciclos de carga) y `bat N` (tabla de 15 celdas: tensión, corriente, temperatura, estados, SOC, coulomb y balanceo). Interroga solo el número de baterías configurado (1–16).
   - **Ciclos:** se leen al arrancar y después cada 12 horas (`cycles_interval_hours`). Una lectura solo se acepta si es numérica y se repite igual en dos consultas seguidas (las comunicaciones son frágiles). Si alguna batería no consigue verificarse **no se bloquea nada**: se sigue con el resto y se reintenta en cada ciclo, manteniendo su último valor verificado. Los valores verificados y el máximo se publican en MQTT y se muestran en la web, indicando qué baterías faltan.
   - **Baterías que no responden:** una lectura `bat` solo vale si llega la tabla completa de 15 celdas. Tras `comm_alarm_failures` fallos seguidos (3 por defecto) la batería se da por sin comunicación: sale de los cálculos y salta la alarma de comunicación. Los valores medios del sistema se recalculan con las baterías que sí responden (la corriente y la capacidad son la suma de ellas). Las alarmas se evalúan sobre el total: basta una batería con alarma para que salte la del sistema.
2. **Calcula** por batería y para todo el sistema: tensión, corriente y temperatura medias, SOC, capacidad, ciclos, estado (Cargando / Descargando / Inactiva) y **alarmas** de voltaje, corriente y temperatura.
3. **Publica** todo en MQTT (topic base configurable) y **crea automáticamente las entidades en Home Assistant**.
4. **Muestra** los datos en una web (puerto 61616) con acceso por usuario y contraseña. La web recibe los datos directamente de la aplicación (no se conecta al broker MQTT).

```
Baterías ── consola RS232 ── conversor TCP/serie ──► Monitor Pylontech ──► Broker MQTT ──► Home Assistant
                                                           │                    │
                                                           └── Web :61616 (datos en directo, sin pasar por MQTT)
```

## Requisitos

- Baterías Pylontech con puerto de consola accesible y un **conversor TCP/serie** (modo servidor TCP, con los parámetros serie de la consola de tu modelo) en la red.
- Un **broker MQTT** (p. ej. Mosquitto) accesible desde el contenedor (la web no lo necesita).
- Docker.

## Instalación con Docker

```bash
mkdir -p /ruta/config
docker run -d \
  --name pylontech-monitor \
  --restart unless-stopped \
  -p 61616:61616 \
  -v /ruta/config:/app/config \
  pajaropinto/pylontech_monitor_es:latest
```

O con Docker Compose, usando [dockercompose/docker-compose.yml](dockercompose/docker-compose.yml) (stack del servidor, red `homeassistant`, IP fija). Los comandos de compilación, publicación y actualización están en [INSTRUCIONES.txt](INSTRUCIONES.txt).

La imagen incluye `sudo`, `nano`, `bash`, `curl`, `jq`, `htop`, `ping`, `dig`, `nc` y `mosquitto_sub`, y el comando `apt` (traduce a `apk`) para instalar otros paquetes: `docker exec -it pylontech-monitor bash`, y dentro `apt update && apt install PAQUETE`.

La primera vez se crea `config/app_config.json` con valores por defecto; edítalo (o usa la pestaña **Configuración** de la web) con la IP y puerto del conversor y los datos del broker.

## Acceso web y usuarios

Abre `http://[servidor]:61616`. Usuario y contraseña iniciales: **`admin` / `admin`** (la web avisa de que debes cambiarla).

| Categoría | Puede |
|---|---|
| `admin` | Ver Totales y Baterías, cambiar la configuración y gestionar usuarios |
| `user` | Ver Totales y Baterías y cambiar su propia contraseña |

- Los usuarios se guardan en `config/users.json` con la contraseña cifrada (PBKDF2-SHA256 con sal).
- El usuario `admin` por defecto se puede eliminar, siempre que quede otro administrador.
- Tras 5 intentos fallidos con un usuario, ese usuario queda bloqueado 30 segundos. La sesión dura 8 horas.
- Si pierdes el acceso: para el contenedor, borra `config/users.json` y arranca; vuelve `admin` / `admin`.
- La web va por HTTP sin cifrar (pensada para red local). La contraseña MQTT nunca llega al navegador.

## Cómo lee las baterías (desde la 3.8)

- **`pwr`** (una sola orden para las 15 baterías): datos del BMS de cada módulo cada pocos segundos (voltaje, corriente, SOC del BMS, celda más alta/baja, temperaturas, estados y alarmas del BMS).
- **`bat N`** por turnos (`cells_per_cycle` baterías en cada vuelta): detalle de las 15 celdas (capacidad restante, energía, estados por celda y balanceo).
- **`stat N`** cada `cycles_interval_hours`: ciclos, **SOH** y contadores de protecciones del BMS.
- Cada respuesta solo se acepta si es la de la orden enviada (eco de la orden, fin "Command completed successfully" y, en `stat`, "Device address N"): el conversor reenvía la salida a todos los clientes y antes se podían colar datos de otra batería.

## Configuración (`config/app_config.json`)

| Parámetro | Por defecto | Descripción |
|---|---|---|
| `num_batteries` | 15 | Baterías instaladas (1–16). Se aplica en caliente |
| `battery_tcp_ip` / `battery_tcp_port` | — | Conversor TCP/serie de la consola |
| `delay_between_batteries` | 2000 | Pausa entre órdenes a la consola (ms, mínimo 100) |
| `delay_between_cycle_battery` | 5 | Cada cuántos minutos se revisan la configuración, el autodescubrimiento y los ciclos pendientes |
| `cycles_interval_hours` | 12 | Cada cuántas horas se leen y verifican los ciclos (1–168) |
| `comm_alarm_failures` | 3 | Lecturas fallidas seguidas para dar una batería por sin comunicación (1–20) |
| `cell_imbalance_mv` | 50 | Alarma de desequilibrio: celda más alta − más baja (mV), salvo por encima de 3,45 V (final de carga) |
| `cells_per_cycle` | 2 | Baterías con lectura de detalle de celdas (`bat N`) en cada vuelta |
| `mqtt_publish_interval_s` | 30 | Cada cuántos segundos se publican los totales en MQTT (la web se actualiza en cada vuelta) |
| `soc_alarm_threshold` | 5 | Alarma de SOC: puntos de % de diferencia entre el SOC de una batería y la mediana de todas (0–100) |
| `mqtt_broker_ip` / `mqtt_broker_port` | — / 1883 | Broker MQTT |
| `mqtt_user` / `mqtt_password` | vacío | Credenciales MQTT (vacío = sin autenticación) |
| `mqtt_topic_base` | `homeassistant/pylon` | Topic base de todos los datos |
| `mqtt_discovery` | `true` | Publicar autodescubrimiento de Home Assistant |
| `mqtt_discovery_prefix` | `homeassistant` | Prefijo de descubrimiento de Home Assistant |
| `mqtt_discovery_celdas` | `false` | Añadir también voltaje y temperatura de cada celda (≈450 entidades) |

La contraseña MQTT nunca sale del servidor: la web no la muestra y, si se deja vacía al guardar, se conserva la actual.

## Datos publicados en MQTT

Con `BASE` = `mqtt_topic_base`:

| Topic | Contenido |
|---|---|
| `BASE/total_system` | Totales: `voltage` (media), `corriente` (suma), `potencia` (W, + = carga), `energia` (kWh almacenados, suma), `temperatura`, `soc`, `estado`, `coulomb`, `cycle` (máx.) y alarmas |
| `BASE/total_battery` | Un objeto `battery_N` por batería con los mismos valores (incluida `potencia` y `energia`) y sus alarmas |
| `BASE/batNN` | Las 15 celdas de la batería NN con todos sus valores y estados |
| `BASE/batNN/alarmas` | Solo existe mientras haya celdas en alarma (ver abajo) |
| `BASE/batNN/estadisticas` | Con retención. Tras cada lectura de `stat`: ciclos, SOH, eventos de protección (suma) y todos los contadores del BMS |
| `BASE/estado_app` | Con retención: `online` / `offline` (mensaje de última voluntad: `offline` al instante si la app cae o el ciclo de lectura se para) |
| `BASE/ciclos` | Con retención. Se publica tras cada lectura verificada: `baterias` (ciclos de cada una), `maximo` y `verificado` (fecha y hora UTC) |

### Alarmas

- Una celda está en alarma de un tipo (voltaje, corriente o temperatura) si su estado no es `Normal`.
- **Sistema** (`total_system`): `alarma_voltage`, `alarma_corriente`, `alarma_temperatura`, `alarma_soc`, `alarma_comunicacion` y `alarma_general` (que reúne todas). Además `baterias_activas` y `baterias_sin_comunicacion`. Valen `OK` si ninguna batería tiene alarma de ese tipo y `ALARMA` si alguna la tiene.
- **Batería** (`total_battery`): `alarma_voltage`, `alarma_corriente`, `alarma_temperatura`, `alarma_soc` y `alarma_comunicacion` de cada batería (`OK` / `ALARMA`; `null` las de datos si no comunica, con estado "Sin comunicación"), y `desviacion_soc` (puntos de SOC respecto a la mediana; en el sistema, `desviacion_soc_max`).
- **SOC:** una batería está en alarma si su SOC se desvía más que `soc_alarm_threshold` de la **mediana de las baterías de su mismo tamaño** (capacidad total estimada parecida, ±15 %): los módulos pequeños suben y bajan de SOC más deprisa. El SOC del sistema está **ponderado por capacidad**.
- **Desequilibrio de celdas** (`alarma_desequilibrio`, `desequilibrio_mv`, `celda_min`/`celda_max`): celda más alta − más baja según el BMS.
- **BMS** (`alarma_bms`, `detalle_bms`): estados del módulo que no son de una celda (SysAlarm, B.V.St, B.T.St, temperatura del MOSFET).
- La **alarma general** reúne voltaje, corriente, temperatura, SOC, desequilibrio, BMS y comunicación.
- **Celda** (`BASE/batNN/alarmas`): solo se publica si hay alguna; indica las celdas y los parámetros en alarma con su estado y valor, p. ej.
  `{"num_celdas":1,"celdas":{"3":{"voltage":{"estado":"High","valor":3.62}}}}`.
  Cuando se despeja, se envía una vez `{"num_celdas":0,"celdas":{}}`.

## Autodescubrimiento de Home Assistant

Con `mqtt_discovery` activo se publican (con retención) las entidades:

- Dispositivo **Pylontech Sistema**: voltaje, corriente, temperatura, SOC, capacidad, ciclos, estado y alarmas (voltaje, corriente, temperatura y general).
- Un dispositivo **Pylontech Batería NN** por batería: los mismos valores, sus alarmas, "Celdas en alarma" (el detalle va en los atributos) y **"Celdas"**, cuyos atributos contienen los datos completos de las 15 celdas (voltaje, corriente, temperatura, estados, SOC, coulomb y balanceo). Conviene excluir esos sensores del recorder (se actualizan cada ciclo).
- Opcional (`mqtt_discovery_celdas`): voltaje y temperatura de cada celda.

Se vuelve a publicar al arrancar y al cambiar el prefijo, el topic base, el número de baterías o la opción de celdas. Si bajas el número de baterías, las entidades que sobran se eliminan solas.

## Estructura del proyecto

Ver [extructura.txt](extructura.txt). Resumen: `src/` (C++ y librerías incluidas), `www/` (web), `config/` (configuración y usuarios), `docker/` (script de construcción y subida), `dockercompose/` (despliegue), `notas/` (análisis y capturas de consola).

## Licencia

MIT — ver [LICENSE.txt](LICENSE.txt).
