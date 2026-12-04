# Revisión del programa pylontech_monitor 3.7 (2026-12-04)

Revisión completa de `src/main.cpp`, `src/auth.hpp` y la web, contrastada con una **captura real de la consola** (`consola/2026-12-04_captura_bat_stat_pwr.txt`: `bat 1`, `stat 1`, `pwr`, solo lectura) y con pruebas del analizador sobre esa captura.

## Lo que está bien

- Cálculos por batería correctos con los datos reales: voltaje = suma de celdas (coincide con `pwr` al mV), corriente en A (signo − = descarga), temperatura en °C, potencia = V × I, energía = V × capacidad restante media de las celdas (≈ 3,25 kWh en un módulo de ~4,9 kWh al 66 %).
- Sistema: voltaje medio, corriente y energía sumadas, alarmas como OR de las baterías, alarma de comunicación y general. Ciclos: el formato real (`CYCLE Times : 92`) se lee bien y la doble lectura funciona.
- Autodescubrimiento, usuarios (PBKDF2, sesiones, roles) y API protegida sin problemas. Comunicación estable: 1 lectura fallida en 6 horas.

## Problemas encontrados (confirmados)

1. **Respuestas de otra batería aceptadas como buenas.** El conversor TCP/serie reenvía toda la salida de la consola a todos los clientes, y el programa abre una conexión por comando: una respuesta puede traer la cola de la orden anterior (visto en la captura). El analizador no comprueba de qué batería es la tabla: en la prueba, una respuesta con `bat 13` seguida de `bat 14` se aceptó como 15 celdas válidas **con los datos de la 14**. Lo mismo puede pasar con `stat` (ciclos). Hay eco del comando (`pylon>bat 13`), marca de fin (`Command completed successfully`) y en `stat` la línea `Device address 1`, así que se puede validar.
2. **El balanceo (BAL) siempre sale "N".** La columna Coulomb ocupa dos campos (`65512 mAH`), así que el programa mira `mAH` en vez de `Y/N`. Probado: una celda con `Y` se lee como `false`.
3. **Bloqueo de horas si el broker deja de responder durante el autodescubrimiento.** Cada mensaje espera 3 × 5 s; con ~771 mensajes son **~3,2 horas** sin leer baterías (medido: 15 s por mensaje). Solo ocurre si el broker no responde (no si rechaza la conexión), pero no tiene sentido seguir.
4. **Cada comando espera 1 s de silencio para dar la respuesta por terminada** y no tiene límite de tiempo: una pasada de 15 baterías tarda ~48 s y el "ciclo de 5 min" dura en realidad ~8 min. Si el conversor no dejara de emitir, el bucle se quedaría colgado.
5. **Riesgos menores:** `send` sin `MSG_NOSIGNAL` (un corte brusco del conversor podría matar el proceso; no se reprodujo en 200 pruebas, es preventivo), la configuración se guarda sin escritura atómica, el HEALTHCHECK solo mira la web (si el bucle de lectura se para, Docker sigue diciendo "healthy").

## Cálculos mejorables

- **SOC del sistema**: media simple, pero hay **10 módulos de ~100 Ah y 5 de ~70 Ah** (11–15). Ponderado por capacidad sale 65,0 % frente a 65,5 % ahora; la diferencia crece cuando los dos grupos se separan.
- **Alarma de SOC**: los módulos de ~70 Ah (13–15) van 12–16 puntos por encima de la mediana al cargar y descargar porque son más pequeños, no por estar mal. Por eso el umbral está en 20, y con 20 apenas detectaría un problema real.
- **"Capacidad" (×15)**: suma de las 15 celdas de un módulo en serie; no es una magnitud física (se mantuvo por continuidad).

## Observación de las baterías (no del programa)

- **Batería 14, celda 8: 3,164 V frente a ~3,310 V del resto (−145 mV)** con ~4 A de descarga; `pwr` lo confirma (Vlow 3171 en la celda 8). También la batería 15, celda 7 (3,247 V, −60 mV). En la zona plana de una LFP es una diferencia grande: conviene vigilarla en reposo y al final de la carga, que es cuando el BMS balancea. Si se mantiene o crece, consultarlo con el distribuidor o con Pylontech.

## Datos útiles que la consola ofrece y no se usan

- `pwr` (un solo comando, las 15 baterías): voltaje, corriente, temperatura del módulo y del MOSFET, celda más baja/alta con su número, estados del BMS (incluido `SysAlarm`) y SOC del BMS.
- `stat`: **SOH**, contadores de apagados, reinicios, sobretensiones, cortocircuitos, etc.
