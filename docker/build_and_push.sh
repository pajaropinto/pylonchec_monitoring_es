#!/bin/sh
# Construye la imagen, la prueba y la sube a Docker Hub (x86-64 y ARM64).
#
#   sh docker/build_and_push.sh            construir + probar + subir
#   sh docker/build_and_push.sh --no-push  construir + probar (sin subir)
#
# La versión sale de src/version.hpp (APP_VERSION). Se suben dos etiquetas:
# la versión (p. ej. 3.1) y latest. La imagen subida es multi-arquitectura
# (PLATFORMS, por defecto linux/amd64 y linux/arm64): Docker elige la que
# corresponde en cada equipo. La arquitectura que no es la de este equipo se
# compila con emulación QEMU (más lenta).
#   PLATFORMS=linux/arm64 sh docker/build_and_push.sh   solo ARM
# Hay que ejecutarlo desde una terminal donde tu usuario pueda usar docker.
set -e

IMAGE="pajaropinto/pylontech_monitor_es"
PLATFORMS="${PLATFORMS:-linux/amd64,linux/arm64}"
BUILDER="pylontech-multiarch"
cd "$(dirname "$0")/.."
VERSION=$(sed -n 's/.*APP_VERSION "\(.*\)".*/\1/p' src/version.hpp | head -1)
[ -n "$VERSION" ] || { echo "No se pudo leer la versión de src/version.hpp"; exit 1; }

echo "==> Construyendo ${IMAGE}:${VERSION} y :latest (para esta máquina)"
docker build --build-arg VERSION="$VERSION" \
    -t "${IMAGE}:${VERSION}" -t "${IMAGE}:latest" .

echo "==> Prueba rápida"
TMP=$(mktemp -d)
NAME="pylontech_smoke_test_$$"
cleanup() {
    docker rm -f "$NAME" >/dev/null 2>&1 || true
    # Los ficheros del volumen de prueba son de root: se borran desde un contenedor
    docker run --rm --entrypoint rm -v "$TMP:/t" "${IMAGE}:${VERSION}" -rf /t/config \
        >/dev/null 2>&1 || true
    rm -rf "$TMP"
}
trap cleanup EXIT

# Configuración de prueba que no apunta a las baterías ni al broker reales
mkdir -p "$TMP/config"
cat > "$TMP/config/app_config.json" <<'CFG'
{"num_batteries": 2, "battery_tcp_ip": "127.0.0.1", "battery_tcp_port": 1, "mqtt_broker_ip": "127.0.0.1", "mqtt_broker_port": 1, "delay_between_batteries": 200, "delay_between_cycle_battery": 1}
CFG
docker run -d --name "$NAME" -v "$TMP/config:/app/config" "${IMAGE}:${VERSION}" >/dev/null

i=0
until [ "$(docker inspect -f '{{.State.Health.Status}}' "$NAME")" = "healthy" ]; do
    i=$((i + 1))
    if [ "$i" -gt 60 ] || [ "$(docker inspect -f '{{.State.Running}}' "$NAME")" != "true" ]; then
        echo "FALLO: el contenedor no llegó a estar 'healthy'. Registro:"
        docker logs --tail 30 "$NAME"
        exit 1
    fi
    sleep 2
done
echo "    contenedor healthy"

docker exec "$NAME" sh -c '
    set -e
    for t in sudo nano apt apk bash curl jq htop nc mosquitto_sub ping dig ip tini; do
        command -v "$t" >/dev/null || { echo "falta la herramienta: $t"; exit 1; }
    done
    echo "    herramientas presentes (sudo, nano, apt/apk, ...)"
    test -f /app/config/app_config.json && test -f /app/config/users.json
    curl -sf http://127.0.0.1:61616/api/health >/dev/null || { echo "/api/health no responde OK"; exit 1; }
    echo "    /api/health responde OK"
    echo "    configuración y usuarios creados en el volumen"
    code=$(curl -s -o /dev/null -w "%{http_code}" -X POST -H "Content-Type: application/json" \
        -d "{\"username\":\"admin\",\"password\":\"admin\"}" http://127.0.0.1:61616/api/login)
    [ "$code" = "200" ] || { echo "el acceso admin/admin dio HTTP $code"; exit 1; }
    echo "    acceso web con admin/admin correcto"
'
ls "$TMP/config" >/dev/null
echo "    ficheros visibles en el lado del anfitrión del volumen"
docker image ls "${IMAGE}:${VERSION}" --format '    tamaño de la imagen: {{.Size}}'

if [ "$1" = "--no-push" ]; then
    echo "==> Terminado (sin subir)"
    exit 0
fi

echo "==> Preparando el constructor multi-arquitectura (${PLATFORMS})"
# Emuladores QEMU de las arquitecturas que no son las de este equipo
# (quedan registrados en el kernel hasta el próximo reinicio)
docker run --privileged --rm tonistiigi/binfmt --install all >/dev/null
if ! docker buildx inspect "$BUILDER" >/dev/null 2>&1; then
    docker buildx create --name "$BUILDER" --driver docker-container >/dev/null
fi
docker buildx inspect "$BUILDER" --bootstrap >/dev/null

if ! docker login >/dev/null 2>&1 </dev/null; then
    echo "==> Acceso a Docker Hub (usa un token de acceso como contraseña)"
    docker login
fi

echo "==> Compilando ${PLATFORMS} y subiendo ${IMAGE}:${VERSION} y :latest"
docker buildx build --builder "$BUILDER" --platform "$PLATFORMS" --pull --push \
    --build-arg VERSION="$VERSION" \
    -t "${IMAGE}:${VERSION}" -t "${IMAGE}:latest" .

echo "==> Publicado ${IMAGE}:${VERSION} y :latest"
docker buildx imagetools inspect "${IMAGE}:${VERSION}" | grep -i 'platform' | sort -u
