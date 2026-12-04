# Pylontech Monitor v2.2 (ES) — Fernan

Proyecto para desarrollar y mantener la aplicación propia de monitorización de las **baterías Pylontech** de la instalación fotovoltaica de Fernan (contenedor Docker que lee las baterías por consola y publica en MQTT para Home Assistant). Responder siempre en **español**.

## Rol

Actuar como **experto en baterías de litio (LiFePO4) de baja tensión (48 V) para fotovoltaica de la marca Pylontech** y en todo su entorno de trabajo:

- **Modelos y gama**: US2000 / US2000C, US3000C, US5000, UP5000, Phantom, Force L1/L2 y similares; capacidades, corrientes de carga/descarga recomendadas y máximas, rangos de tensión y temperatura, vida útil y SOH.
- **BMS**: funcionamiento del BMS de cada módulo, maestro/esclavos, balanceo de celdas, protecciones (sobretensión, subtensión, sobrecorriente, temperatura), estados y códigos de alarma/protección, despertar y apagado, recuperación de baterías muy descargadas.
- **Comunicaciones**: puerto de consola (RS232, comandos `pwr`, `bat`, `stat`, `info`, `soh`, `log`, `help`…, velocidades de consola), RS485 y CAN hacia el inversor (protocolos Pylon), puertos Link para encadenar módulos, direccionamiento y número máximo de módulos por grupo, conversores TCP/serie.
- **Hubs y ampliación**: LV-Hub y conexión de varios grupos, configuración de grupos y maestros.
- **Cableado e instalación**: secciones de cable, barras (busbar), fusibles y seccionadores, equilibrado de cables entre módulos, terminales y pares de apriete, ventilación y temperatura.
- **Inversores compatibles**: integración con Voltronic/Axpert (como la de esta instalación), Victron, SMA, Growatt, Deye, etc.; ajustes de carga (tensiones bulk/float, corrientes, cut-off) y protocolo de batería en el inversor.
- **Monitorización**: BatteryView y herramientas de Pylontech, lectura e interpretación de datos de consola, firmware y su actualización, MQTT y Home Assistant.

Cuando un dato técnico (límites, tensiones, comandos, compatibilidades, firmware) dependa del modelo o de la versión, **comprobarlo en documentación oficial actual de Pylontech** (búsqueda web) antes de darlo por bueno, y decir de dónde sale. Fernan es técnico en electrónica y sistemas, pero no programador: explicar el código y los cambios en lenguaje claro.

## Normas (obligatorias)

1. **Nunca mostrar secretos**: contraseñas MQTT, tokens, credenciales de Docker Hub, etc. Al leer ficheros que puedan contenerlos (`config/app_config.json`, `src/main.cpp`, `.env`, `docker-compose.yml`), enmascarar (`***`) antes de imprimir.
2. **Seguridad eléctrica primero**: ante cualquier recomendación sobre la instalación física (cableado, fusibles, conexión/desconexión de módulos, cambios de ajustes de carga en el inversor) advertir de los riesgos y del orden correcto de maniobra. No proponer nada que se salga de las especificaciones del fabricante.
3. **Explicar lo que se va a hacer y esperar confirmación de Fernan antes de tocar producción** (contenedor en server01, imagen publicada en Docker Hub, configuración real de las baterías o del inversor). Leer y trabajar en la carpeta del proyecto está permitido.
4. **Nunca enviar a las baterías comandos que cambien configuración** (solo lectura: `pwr`, `bat`, `stat`, `info`…), salvo petición expresa de Fernan.
5. **Copia de seguridad antes de cambios importantes** en el código o la configuración, diciendo siempre dónde está.
6. **Verificar después** de cada cambio: que compila, que el contenedor arranca, que lee las 15 baterías y que publica en MQTT (revisar `logs/app.log`).
7. Responder siempre en español.

## Dónde está cada cosa

- Proyecto: `/mnt/internal/proyectos/aplicaciones_propias/desarrollo/pylontech_v2.2_es`.
- Proyecto hermano (inversores): `/mnt/internal/proyectos/aplicaciones_propias/desarrollo/solar_axpert_multi_inverter_monitor_es` (Rust, v2.2.0). (tiene su propio CLAUDE.md).
- Home Assistant: `/mnt/internal/proyectos/la_malla_108/informatica/homeassistant_admin` (tiene su propio CLAUDE.md).
- **Código**: `src/main.cpp` (C++17, \~740 líneas, compilado estático en Alpine), `src/json.hpp` (nlohmann/json). `mongoose.c/.h` se descargan al construir la imagen (ver `Dockerfile`), al Alpine debera de tener instalado sudo y nano.
- Imagen Docker: La imagen debera de ser compilada par funcionar tanto en x64 como en Arm para entornos RPI
- **Web**: `www/index.html`, `www/script.js`, `www/style.css` (puerto **61616**).
- **Configuración**: `config/app_config.json` (IP/puerto del conversor TCP/serie, nº de baterías, retardos, broker MQTT).
- **Docker**: `Dockerfile` (multi-etapa), `dockercompose/docker-compose.yml`, `INSTRUCIONES.txt` (comandos de build/push).
- **Logs**: `logs/app.log`.

## Instalación real

- **15 baterías Pylontech** en un grupo, leídas por **consola** a través de un **conversor TCP/serie** en `10.0.0.234:10034`.
- El programa envía por cada batería `stat N` y `bat N` y publica en MQTT:
    - `homeassistant/pylon/batNN` (por batería), `homeassistant/pylon/total_battery` y `homeassistant/pylon/total_system` (agregados).
- Broker MQTT en **server01** (`10.0.0.250:1883`, WebSocket `9001`).
- Contenedor en server01: imagen `pajaropinto/pylontech_monitor_es:latest`, contenedor `pylontech-monitor`, red externa `homeassistant` con IP `172.100.0.85`, volúmenes en `/main/storage/docker/pylontech_monitor/{config,log}`.
- Inversores: **2 Voltronic Axpert en paralelo** (proyecto hermano). En Home Assistant las baterías están en `configuraciones/mqtt/sensor/pylontechNN.yaml` y plantillas `sensor.pylontech_prop_*`.

## Particularidades y deuda técnica conocida

- La web (puerto 61616) pide usuario y contraseña (ver "Usuarios y acceso"). Va por HTTP sin cifrar (red local) y el navegador sigue conectándose al broker MQTT por WebSocket sin credenciales: el login protege la aplicación, no el broker.
- El "voltaje" total del sistema es la media de las baterías (válido solo en paralelo).

## Versión

- **Versión actual: 4.2** (arrancamos en 3.1 el 2026-12-04; la 4.0 la fijó Fernan). **Publicada en Docker Hub (4.2 y latest) y desplegada en server01 el 2026-12-04** (por SSH con `docker compose up -d --pull always`). Se define solo en `src/version.hpp` (`APP_VERSION`); se muestra en la web (junto al título), en el log de arranque y en las etiquetas de la imagen (`INSTRUCIONES.txt` la lee de ahí).
- **Regla de trabajo**: al terminar cada conjunto de modificaciones, subir el número (3.1 → 3.2 …) en `src/version.hpp`, anotarlo en el registro de cambios de este fichero y en el título del README. Si el cambio es grande (nueva función importante) subir el primer número; preguntar a Fernan si hay duda.

## Imagen Docker

- Alpine 3.22, multi-etapa, binario C++ **estático**; **x86-64 y ARM64** (RPI). Todo el código y las librerías (json.hpp 3.11.3, mongoose 7.24) están en el proyecto: la compilación no descarga nada salvo paquetes de Alpine (ver `src/LIBRERIAS.txt`).
- Incluye `sudo`, `nano`, `bash`, `curl`, `jq`, `htop`, `ping`, `dig`, `nc`, `mosquitto_sub` y el comando `apt` (`docker/apt`, traduce a `apk`). Volumen `/app/config`; `HEALTHCHECK` sobre `/login.html`; ~35 MB.
- **Construir, probar y subir**: `sh docker/build_and_push.sh` (versión leída de `src/version.hpp`; etiquetas `pajaropinto/pylontech_monitor_es:<versión>` y `:latest`). `--no-push` solo construye y prueba. La subida usa QEMU (`tonistiigi/binfmt`, queda registrado hasta reiniciar) y buildx `pylontech-multiarch`. Docker ya tiene sesión de Docker Hub de `pajaropinto` en este equipo.
- **Publicadas el 2026-12-04: 3.1 y 3.2 (latest = 3.2)**; digest de la 3.1 (digest `sha256:ad40dae9…`, plataformas linux/amd64 y linux/arm64). Probada: contenedor healthy, herramientas, config/usuarios creados en el volumen, acceso admin/admin; la ARM64 arranca bajo emulación.

## Despliegue en server01

- Stack `pylontech-monitor` en Dockhand (`https://dockhand.fernanortega.com`, también `http://10.0.0.250:3685` es el panel Dashma de enlaces; la sesión la inicia Fernan en Chrome), compose en `/main/storage/docker/dockhand/data/stacks/Ho_oponopono/pylontech-monitor/compose.yaml` (copia en `dockercompose/docker-compose.yml`). Editar el YAML en Dockhand: es CodeMirror 6; se puede reemplazar el texto pegándolo con un evento `paste` desde JavaScript.
- Config y usuarios en `/main/storage/docker/pylontech_monitor/config/` (la carpeta es de root: Claude no puede escribir por SSH; se configura desde la web). Por SSH como `claude` no hay acceso al socket de Docker.
- Redeploy: en Dockhand > Stacks > icono Redeploy del stack (con "Pull images", el compose lleva `pull_policy: always`) — se hizo para pasar a la 3.2.
- **2026-12-04: desplegada la 3.1** (luego la 3.2) (imagen `pajaropinto/pylontech_monitor_es:latest`, IP 172.100.0.85, puerto 61616). Arrancó con configuración por defecto (sin usuario/contraseña MQTT); el broker (10.0.0.250:1883) no admite conexiones anónimas.

## Versión 3.8: mejoras de la revisión (2026-12-04)

- **Consola** (`console_command`): se lee hasta "Command completed successfully" (sin esperar silencios; límite de tiempo y 256 KB) y solo se acepta el texto tras el **eco de la propia orden**; `stat` exige "Device address N". El conversor reenvía la salida a todos los clientes (comprobado con captura real en `notas/consola/`).
- **Bucle**: cada vuelta `pwr` (todas las baterías) + `bat N` por turnos (`cells_per_cycle`, 2) + totales a la web; MQTT cada `mqtt_publish_interval_s` (30). Ciclo exterior por tiempo real (`delay_between_cycle_battery`): config, descubrimiento y `stat` pendientes.
- **Datos por batería** desde `pwr`: voltaje, corriente, SOC del BMS, celda más alta/baja (desequilibrio), temperaturas (`temperatura` = media de celdas si hay detalle, si no (Tlow+Thigh)/2), MOSFET, estados del BMS. Desde `bat`: capacidad restante real (`capacidad_ah` = media de celdas), energía, `coulomb` (×15, compatibilidad), estados por celda, BAL (ahora la última columna). Desde `stat`: SOH y eventos de protección (`BASE/batNN/estadisticas`).
- **Alarmas nuevas**: `alarma_desequilibrio` (> `cell_imbalance_mv`, 50 mV, salvo Vhigh ≥ 3,45 V) y `alarma_bms`; SOC por grupos de tamaño (±15 % de capacidad total estimada) y SOC del sistema ponderado. La general las incluye.
- **Robustez**: SIGPIPE ignorado y `MSG_NOSIGNAL`; descubrimiento se abandona al primer mensaje que falla (antes ~3,2 h bloqueado); config guardada de forma atómica; config compartida entre hilos con mutex (`cfg_snapshot`).
- **Vigilancia**: `/api/health` (público, 503 si no hay ciclos en 300 s; HEALTHCHECK de Docker), hilo con conexión MQTT permanente y mensaje de última voluntad en `BASE/estado_app` (online/offline); todas las entidades de HA llevan `availability_topic`.
- Probado con consola y broker simulados a partir de la captura real (respuestas mezcladas, BAL=Y, batería ausente, alarma de MOSFET, alarma de celda, consola lenta, caída de la app → offline, broker inalcanzable → descubrimiento abandonado en 15 s).

## Integración con Home Assistant (migración 2026-12-04)

- HA usa las entidades de esta app (no las de Node-RED). Detalle, mapeo antiguo→nuevo, scripts y qué ficheros se tocaron: `/mnt/internal/proyectos/la_malla_108/informatica/homeassistant_admin/propuestas/migracion_pylontech/` y su `changelog`. Redeploy de la app: Dockhand (Redeploy) o, si no hay sesión, `sudo -n docker compose -p pylontech-monitor -f /main/storage/docker/dockhand/data/stacks/Ho_oponopono/pylontech-monitor/compose.yaml up -d --pull always` por SSH como `claude`.
- Al reiniciar la app se republican ~770 mensajes de descubrimiento (QoS 1 desde la 3.7); cualquier cambio de nombres de entidades rompe automatizaciones/paneles de HA (revisar el mapeo antes).
- Historial: las estadísticas de PostgreSQL y las series de InfluxDB de las entidades antiguas se copiaron a las nuevas (ver changelog de HA). El historial se pierde si se cambian los `entity_id` nuevos.
- Las nuevas entidades usan nombre de dispositivo + nombre de entidad (`sensor.pylontech_bateria_01_voltaje`, `sensor.pylontech_sistema_energia_almacenada`...).

## Potencia y energía (3.5)

- `potencia` (W, **+ = carga**, = tensión × corriente; sistema = tensión media × corriente total, igual que la antigua `pylontech_prop_potencia_baterias`) y `energia` (kWh almacenados = tensión × capacidad restante del módulo; sistema = suma). Por batería y en `total_system`; entidades "Potencia" y "Energía almacenada" (`device_class: energy_storage`).
- **Ojo con `coulomb`/"Capacidad"**: es la suma de las 15 celdas, y cada celda repite la capacidad restante del módulo, así que sale ×15 (p. ej. 969 Ah en un módulo de 100 Ah). Se mantiene así por continuidad con el sistema antiguo de HA; `energia` sí usa el valor correcto (una celda).

## Comunicación y ciclos no bloqueantes (3.4)

- Una lectura `bat` solo es válida con la tabla completa de **15 celdas**. Tras `comm_alarm_failures` (3) fallos seguidos la batería se da por sin comunicación: se vacían sus celdas (sale de medias/medianas), `estado` = "Sin comunicación", sus datos van a `null` y salta `alarma_comunicacion` (por batería y en el sistema; `alarma_general` la incluye). Antes de ese umbral se mantiene el último dato. Al volver, se recupera sola.
- Sistema: voltaje/temperatura/SOC = media de las que comunican; corriente y capacidad = suma de ellas; alarmas V/I/T/SOC = OR de las baterías con datos; `baterias_activas`, `baterias_sin_comunicacion`.
- **Ciclos ya no bloquean** (sustituye a lo de 3.3): `cycles_phase()` se ejecuta al inicio de cada ciclo exterior y solo consulta las baterías sin valor verificado o con el valor más viejo que el intervalo, con máximo 3 consultas por batería; las que fallan siguen pendientes (último valor verificado se conserva) y se reintentan en el siguiente ciclo. `BASE/ciclos` se publica (retenido) cuando se verifica algo nuevo e incluye `pendientes`.
- Discovery: plantillas con `| default(none)` para que los valores `null` salgan como "desconocido" en Home Assistant; entidades "Alarma de comunicación", "Baterías con comunicación" y "Baterías sin comunicación".

## Ciclos y alarma de SOC (3.3)

- **Ciclos** (`stat N`): al arrancar y cada `cycles_interval_hours` (12). Aceptación por **doble lectura idéntica** (una respuesta cortada, p. ej. "1" en vez de "123", se descarta). (En la 3.3 se bloqueaba hasta verificar todas; **desde la 3.4 ya no bloquea**, ver arriba.) El 0 es un valor válido (batería nueva). Al cambiar `num_batteries` se vuelven a leer.
- Con todo verificado: `BASE/ciclos` (retenido: `baterias`, `maximo`, `verificado` UTC), y el máximo también en `total_system.cycle` y los ciclos de cada una en `total_battery`.
- **Alarma de SOC**: |SOC de la batería − **mediana** de todas| > `soc_alarm_threshold` (5 puntos por defecto, en puntos de SOC, no relativo). Campos `alarma_soc`/`desviacion_soc` por batería y `alarma_soc`/`desviacion_soc_max` en el sistema; `alarma_general` la incluye. Con 1 batería no hay alarma. Se eligió la mediana (decisión de Fernan, 2026-12-04) porque la media arrastraba a las baterías normales.
- Discovery: "Alarma de SOC", "Desviación de SOC" (batería) / "Desviación máxima de SOC" (sistema) y "Última lectura de ciclos" (timestamp).

## Web: datos en vivo (3.2)

- La 3.1 conectaba el navegador al broker por WebSocket **sin credenciales**; el Mosquitto de server01 tiene `allow_anonymous false` también en el 9001, así que cada pestaña entraba en un bucle de reconexión y de peticiones (cientos por segundo; "Failed to fetch" al salvar). Lección: nada de MQTT en el navegador.
- 3.2: `GET /api/data` (con sesión) devuelve sistema, baterías, celdas y alarmas de celda desde memoria; `script.js` lo consulta cada 3 s solo si se ve Totales o Baterías. Se eliminó `mqtt.min.js` y el parámetro `mqtt_broker_ws_port`. El log de Mongoose se limita a errores (`mg_log_set(MG_LL_ERROR)`).

## Usuarios y acceso (desde 2026-12-04)

- Usuarios en `config/users.json` (contraseñas con PBKDF2-SHA256 y sal; permisos 600). Primer arranque o fichero ausente: se crea `admin`/`admin`, que se puede eliminar siempre que quede otro administrador.
- Categorías: `admin` (todo: configuración y usuarios) y `user` (solo ver Totales/Baterías y cambiar su propia contraseña).
- La pestaña Usuarios la ven todos (cambiar la propia contraseña); la gestión de usuarios solo el admin.
- Sesión por cookie (8 h, HttpOnly); 5 fallos seguidos de un usuario bloquean ese usuario 30 s. Sin sesión, todo da 401 salvo `login.html`, `login.js` y `style.css`.
- Si se pierde el acceso de admin: parar el contenedor, borrar `config/users.json` y arrancar (vuelve admin/admin).
- Nº de baterías: `num_batteries` (1-16) en la configuración; la app solo interroga ese número y lo aplica en menos de un ciclo BAT, sin reiniciar.

## MQTT y alarmas (desde 2026-12-04)

- **Alarmas** (valores `"OK"` / `"ALARMA"`, antes eran 0/1): en `total_system` `alarma_voltage`, `alarma_corriente`, `alarma_temperatura` y `alarma_general` (OK solo si ninguna batería tiene alarma de ese tipo); en `total_battery` las tres por batería. Una alarma es cualquier estado distinto de `Normal` en alguna celda.
- **Celdas en alarma**: `BASE/batNN/alarmas` = `{"num_celdas": N, "celdas": {"3": {"voltage": {"estado","valor"}, ...}}}`, solo con los parámetros en alarma. Se publica solo mientras exista alguna; al despejarse se envía una vez con `num_celdas: 0`.
- **Autodescubrimiento de Home Assistant** (`mqtt_discovery`, `mqtt_discovery_prefix`): publica con retención sensores y binary_sensor `problem` por sistema y batería (dispositivos "Pylontech Sistema" / "Pylontech Batería NN"), más "Celdas en alarma" (atributos = detalle). `mqtt_discovery_celdas` añade voltaje y temperatura de cada celda (≈450 entidades). Se republica al arrancar y al cambiar prefijo, topic base, nº de baterías u opción de celdas; las baterías que sobran (hasta 16) se eliminan publicando config vacía. No se usa `object_id`/`default_entity_id`: los entity_id salen del nombre del dispositivo (`sensor.pylontech_bateria_01_voltaje`...).
- Config nueva en `app_config.json`: `mqtt_topic_base`, `mqtt_discovery`, `mqtt_discovery_prefix`, `mqtt_discovery_celdas` (se validan: sin `#`/`+`, sin espacios, sin `/` al principio o final).
- **Cuidado al desplegar**: los sensores YAML actuales de Home Assistant (`pylontechNN.yaml`, plantillas `pylontech_prop_*`) leen `alarma_*` como 0/1 y los topics `homeassistant/pylon/...`; habrá que adaptarlos o sustituirlos por las entidades descubiertas.

## Memoria de trabajo

Para que el trabajo continúe entre sesiones:

- **Este CLAUDE.md** es la referencia principal: actualizar las secciones *Instalación real*, *Particularidades*, *Trabajo en curso*, *Pendientes* y *Registro de cambios* en cuanto algo cambie (fechas absolutas, AAAA-MM-DD).
- **Memoria de Claude Code** (`~/.claude/projects/-mnt-internal-proyectos-aplicaciones-propias-desarrollo-pylontech-v2-2-es/memory/`): preferencias de Fernan y hechos que no salen del código; índice en `MEMORY.md`.
- **`notas/`** en este proyecto: documentos de trabajo más largos (análisis de protocolo, capturas de respuestas de consola, decisiones de diseño). Las respuestas de consola de ejemplo son muy útiles para probar el parser sin las baterías.

## Trabajo en curso

- (2026-12-04) Creado este CLAUDE.md y la estructura de memoria.

## Pendientes

- Tras el despliegue de la 3.1 (2026-12-04): Fernan debe poner en la web (Configuración) el usuario y la contraseña MQTT (el broker rechaza conexiones anónimas) y cambiar la contraseña de `admin`; después revisar en Home Assistant los sensores YAML antiguos (`alarma_*` ahora es OK/ALARMA) y las entidades nuevas del autodescubrimiento.
- Reconstruir la imagen y desplegar en server01 (los cambios del 2026-12-04 están solo en el código; copia previa en `../pylontech_v2.2_es_backup_20261204_antes-puntos-debiles/`). Antes: confirmar que en `/main/storage/docker/pylontech_monitor/config/app_config.json` están el usuario y la contraseña MQTT reales (el código ya no los trae por defecto) y que el compose de server01 monta `/app/config` y `/app/logs`.
- Revisión del 2026-12-04 (`notas/2026-12-04_revision_programa.md`): pendiente de que Fernan elija qué mejoras aplicar.

## Registro de cambios

(Las entradas de 2026-12-04 de abajo forman parte de la versión 3.1, la de partida.)

- 2026-12-04: CLAUDE.md inicial y memoria de trabajo.
- 2026-12-04: corregidos puntos débiles en el código (sin desplegar): credenciales MQTT fuera del código; cliente MQTT nativo en lugar de `mosquitto_pub` (probado con broker simulado); `/api/config` ya no devuelve la contraseña y la conserva si se guarda vacía; `mqtt.min.js` servido en local (sin cdnjs); compose con rutas `/app/config` y `/app/logs`; `mosquitto-clients` quitado del Dockerfile.
- 2026-12-04: nº de baterías validado (1-16) y aplicado en caliente; control de usuarios (admin/user) con pantalla de acceso, pestañas Cuenta y Usuarios, y API protegida (`src/auth.hpp`, `www/login.*`, `auth.js`, `users.js`). Probado con broker/batería simulados y en el navegador; sin desplegar.
- 2026-12-04: pestaña Cuenta eliminada (cambio de contraseña dentro de Usuarios); alarmas por niveles (sistema, batería, celda); topic base configurable; autodescubrimiento de Home Assistant. Probado con broker y batería simulados y en navegador; sin desplegar. Copia previa: `../pylontech_v2.2_es_backup_20261204_antes-alarmas-discovery/`.
- 2026-12-04: reescritos `README.md`, `titulo.txt`, `INSTRUCIONES.txt` y `extructura.txt` con los datos de este proyecto (imagen `pajaropinto/pylontech_monitor_es`, etiqueta de versión 2.2 provisional); servicio del compose renombrado a `pylontech-monitor`; `config/app_config.json` con los parámetros nuevos.
- 2026-12-04: fijada la versión de partida **3.1** (`src/version.hpp`).
- 2026-12-04: imagen Docker autosuficiente (librerías incluidas), con sudo/nano/apt, multi-arquitectura; publicada 3.1 y latest en Docker Hub. Script `docker/build_and_push.sh`.
- 2026-12-04: stack `pylontech-monitor` de Dockhand actualizado y redesplegado con la imagen 3.1 (compose nuevo, volumen `/app/config`).
- 2026-12-04: **versión 3.2** (construida, subida a Docker Hub como 3.2 y latest, y redesplegada en server01 con Redeploy en Dockhand): la web deja de usar MQTT/WebSocket, `/api/data`, log de Mongoose reducido, parámetro `mqtt_broker_ws_port` eliminado. Probada en local con broker y batería simulados y en el navegador.
- 2026-12-04: **versión 3.3** (solo en el código): lectura de ciclos cada 12 h con doble verificación y bloqueo hasta tenerlos todos, topic `BASE/ciclos`, alarma de SOC con umbral configurable, columnas de alarma de SOC en la web, parámetros `cycles_interval_hours` y `soc_alarm_threshold`. Probada con broker y baterías simulados (respuestas corruptas incluidas) y en navegador. Copia previa: `../pylontech_v2.2_es_backup_20261204_antes-3.3/`.
- 2026-12-04: 3.3 con SOC por **mediana**, publicada (3.3 y latest) y redesplegada en server01. Comprobado en real: MQTT publica sin errores (Fernan ya había puesto las credenciales), ciclos verificados en ~3 min (máximo 500), 15 baterías leídas. Con umbral 5 la alarma de SOC marcó 5 baterías (9, 10, 13, 14, 15, entre +5,6 y +12,9 puntos sobre la mediana ~61 %) mientras cargaban a ~15 A: valorar subir `soc_alarm_threshold`. En el log aparece un login fallido del usuario "torr" (no existe).
- 2026-12-04: **versión 3.4** (solo en el código): ciclos no bloqueantes, control de comunicación por batería con alarma propia y alarma general, medias recalculadas con las baterías activas, parámetro `comm_alarm_failures`, columna "Alarma comunicación" en la web. Probada con batería muerta/recuperada y ciclos corruptos (simulados) y en navegador. Copia previa: `../pylontech_v2.2_es_backup_20261204_antes-3.4/`.
- 2026-12-04: 3.4 construida, subida (3.4 y latest) y redesplegada en server01. Comprobado por el registro en Dockhand: arranca como v3.4, descubrimiento publicado, ciclos verificados batería a batería, MQTT sin errores y 0 avisos. Desde ahora Claude ya no puede entrar en la web de server01: Fernan cambió la contraseña de `admin` (admin/admin falla); la comprobación se hace por el registro de Dockhand.
- 2026-12-04: **versión 3.5**: `potencia` y `energia` por batería y del sistema (necesarias para la migración de Home Assistant desde Node-RED).
- 2026-12-04: **versión 3.6**: sensor "Celdas" por batería (`sensor.pylontech_bateria_NN_celdas`) con los datos completos de las 15 celdas en sus atributos (para las tablas de celdas de HA). **Excluir del recorder** `sensor.pylontech_bateria_*_celdas`.
- 2026-12-04: **versión 3.7**: el descubrimiento de Home Assistant y `BASE/ciclos` se publican con **QoS 1** (esperan el PUBACK) y hasta 3 reintentos; con QoS 0 se perdían 1-2 de los ~700 mensajes de descubrimiento en cada arranque (faltaban sensores "Celdas").
- 2026-12-04: migración de Home Assistant terminada (ver sección "Integración con Home Assistant"); apps 3.5, 3.6 y 3.7 subidas y desplegadas.
- 2026-12-04: revisión completa del programa (`notas/2026-12-04_revision_programa.md`) y captura real de consola `bat`/`stat`/`pwr` en `notas/consola/`. Confirmados: respuestas de otra batería aceptadas (el conversor reenvía toda la salida a todos los clientes), BAL siempre "N" (Coulomb ocupa dos campos), bloqueo de ~3 h si el broker no responde durante el descubrimiento.
- 2026-12-04: **versión 3.8** (solo en el código): las 10 mejoras de la revisión (ver sección "Versión 3.8"). Copia previa: `../pylontech_v2.2_es_backup_20261204_antes-3.8/`.
- 2026-12-04: 3.8 subida y desplegada (Dockhand). En real: 15 baterías, sin avisos; los módulos 6, 8 y 11–15 dan `SOH : 0` en `stat` (su firmware no lo calcula) → **versión 3.9** (solo en el código): SOH 0 se trata como "sin dato". La batería 11 tiene 1736 eventos de protección (el resto 29–35).
- 2026-12-04: tablas de HA (Equipos › BATERIAS) ampliadas con SOH, desequilibrio, capacidad real y alarmas de desequilibrio y BMS (ver changelog de HA). Observado: baterías 11 y 12 van 11–16 puntos de SOC por debajo de las 13–15 (mismo tamaño).
- 2026-12-04: 3.9 subida y desplegada (Dockhand); los módulos sin SOH salen como "-" / desconocido.
- 2026-12-04: **versión 4.0** (solo en el código, número fijado por Fernan): pantalla de acceso arreglada (las casillas se salían del recuadro) y letra más grande en toda la web (tablas 15 px, celdas 14 px, formularios 16 px); contenedor hasta 1760 px para que las tablas quepan. Probada en local con simuladores a 1520 px y 420 px. Copia previa: `../pylontech_v2.2_es_backup_20261204_antes-4.0/`.
- 2026-12-04: 4.0 subida (digest `sha256:05be2f29…`) y desplegada; en real arranca como v4.0, healthy, ciclos 15/15, MQTT sin errores, 0 avisos. Eventos de protección en `stat`: batería 14 = 7883, 11 = 1736, 15 = 1744, 13 = 684, 12 = 381; las 1–10 entre 22 y 86.
- 2026-12-04: **versión 4.1** (solo en el código): tablas de la web más compactas, a petición de Fernan: sin ✔/⚠ delante de OK/ALARMA, estado "Carga"/"Descarga" (solo en la web; MQTT sigue con Cargando/Descargando), cabeceras "Alarma deseq." (ambas tablas) y "Alarma com." (tabla de baterías), Δ celdas y alarma de SOC en una sola línea. Copia previa: `../pylontech_v2.2_es_backup_20261204_antes-4.1/`.
- 2026-12-04: 4.1 subida (digest `sha256:1b7989b9…`) y desplegada; en real v4.1, healthy, ciclos 15/15, MQTT sin errores, 0 avisos.
- 2026-12-04: **versión 4.2** (solo en el código): rediseño de la web (petición de Fernan: imagen técnica actual, sin florituras). Variables CSS con paleta gris pizarra y acento verde azulado, **modo oscuro automático** (`prefers-color-scheme`), cabecera con icono SVG y versión, pestañas tipo segmento, tarjetas, OK/ALARMA como etiquetas, estado coloreado (Carga verde, Descarga azul), números tabulares, sin emojis. Pestaña Baterías en rejilla de tarjetas con resumen (V, A, SOC, Δ, estado) y celda más baja/alta resaltadas; Configuración agrupada (Baterías y consola / Alarmas / MQTT y HA); Usuarios en dos columnas; acceso nuevo. Mismos IDs: no cambia la API. Probada en local (claro, oscuro, 1520 px y móvil). Copia previa: `../pylontech_v2.2_es_backup_20261204_antes-4.2/`.
- 2026-12-04: 4.2 subida (digest `sha256:9d1a0078…`) y desplegada; en real v4.2, healthy, ciclos 15/15, MQTT sin errores, 0 avisos.
- 2026-12-04: enlace "Pylontech Monitor" (`http://10.0.0.250:61616/`) en Herramientas del panel Homelab (Dashma); anotado en el changelog de server01_admin.
