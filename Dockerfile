# =============================================================================
# Monitor Pylontech — imagen Docker (x86-64 y ARM64)
#
# Compilación en dos etapas:
#   1) builder : Alpine + g++ — compila un binario C++ ESTÁTICO (musl)
#   2) runtime : Alpine       — binario + web + herramientas de administración
#
# Todo el código y las librerías (json.hpp, mongoose, mqtt.min.js) están en el
# proyecto: la compilación no descarga nada de internet salvo los paquetes de
# Alpine, y la imagen resultante no depende de nada externo salvo el broker MQTT
# y el conversor TCP/serie de las baterías.
#
# Volumen:  /app/config  ← configuración (app_config.json) y usuarios (users.json)
# =============================================================================

# ── Etapa 1: compilar ────────────────────────────────────────────────────────
FROM alpine:3.22 AS builder
RUN apk add --no-cache build-base
WORKDIR /build
COPY src/ ./src/
RUN g++ -static -std=c++17 -O2 -pthread \
        src/main.cpp src/mongoose.c -o pylontech_monitor && \
    # el binario debe ser totalmente estático
    ! ldd pylontech_monitor 2>/dev/null | grep -q '=>'

# ── Etapa 2: imagen final ────────────────────────────────────────────────────
FROM alpine:3.22

ARG VERSION=dev
LABEL org.opencontainers.image.title="Monitor Pylontech" \
      org.opencontainers.image.description="Monitor de baterias Pylontech: web con usuarios, MQTT y autodescubrimiento de Home Assistant" \
      org.opencontainers.image.version="${VERSION}" \
      org.opencontainers.image.licenses="MIT"

# Imprescindibles:  tini (señales y procesos zombi), tzdata (zonas horarias)
# Administración:   sudo nano bash less curl jq htop procps
#                   iproute2 iputils bind-tools (ip, ping, dig)
#                   netcat-openbsd      → nc -vz IP PUERTO (probar el conversor TCP/serie)
#                   mosquitto-clients   → mosquitto_sub -h IP -t 'homeassistant/pylon/#' -v
RUN apk add --no-cache \
        tini tzdata ca-certificates \
        sudo nano bash less curl jq htop procps \
        iproute2 iputils bind-tools netcat-openbsd mosquitto-clients

# "apt" para quien lo escriba por costumbre (Alpine usa apk)
COPY docker/apt /usr/local/bin/apt
RUN chmod +x /usr/local/bin/apt

WORKDIR /app
COPY --from=builder /build/pylontech_monitor ./pylontech_monitor
COPY www/ ./www/
# La configuración y los usuarios se crean solos en el primer arranque
RUN mkdir -p config

ENV TZ=Europe/Madrid

EXPOSE 61616
VOLUME ["/app/config"]

HEALTHCHECK --interval=30s --timeout=5s --start-period=10s --retries=3 \
    CMD wget -q -O /dev/null http://127.0.0.1:61616/api/health || exit 1

ENTRYPOINT ["/sbin/tini", "--"]
CMD ["./pylontech_monitor"]
