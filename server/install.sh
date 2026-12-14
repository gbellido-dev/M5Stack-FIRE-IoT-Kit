#!/usr/bin/env bash
# Instalador del mando musical por voz en la Raspberry Pi con moOde.
# Uso (desde la carpeta server/):   ./install.sh            (modo Gemini)
#                                    ./install.sh --local    (añade Whisper local)
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
USUARIO="$(id -un)"
LOCAL=0
[[ "${1:-}" == "--local" ]] && LOCAL=1

echo "==> Paquetes del sistema"
sudo apt-get update -qq
sudo apt-get install -y -qq python3-venv python3-pip ffmpeg unzip curl

echo "==> Deno (yt-dlp lo necesita para YouTube)"
if ! command -v deno >/dev/null; then
  curl -fsSL -o /tmp/deno.zip \
    https://github.com/denoland/deno/releases/latest/download/deno-aarch64-unknown-linux-gnu.zip
  sudo unzip -o -q /tmp/deno.zip -d /usr/local/bin && rm /tmp/deno.zip
fi
deno --version | head -1

echo "==> Entorno de Python"
python3 -m venv "$DIR/.venv"
"$DIR/.venv/bin/pip" install -q --upgrade pip
"$DIR/.venv/bin/pip" install -q -r "$DIR/requirements.txt"
if [[ $LOCAL == 1 ]]; then
  "$DIR/.venv/bin/pip" install -q -r "$DIR/requirements-local.txt"
fi

echo "==> Configuración"
if [[ ! -f "$DIR/config.env" ]]; then
  cp "$DIR/config.example.env" "$DIR/config.env"
  [[ $LOCAL == 1 ]] && sed -i 's/^CEREBRO=.*/CEREBRO=local/' "$DIR/config.env"
  echo "   Creado config.env: edítalo (nano $DIR/config.env)"
fi

echo "==> Carpeta de descargas dentro de la biblioteca de moOde"
# shellcheck disable=SC1091
set -a; source "$DIR/config.env"; set +a
DEST="${MUSIC_ROOT:-/var/lib/mpd/music}/${DOWNLOAD_SUBDIR:-SDCARD/YouTube}"
sudo mkdir -p "$DEST"
sudo chown "$USUARIO" "$DEST"
echo "   $DEST"

echo "==> Servicio que arranca solo"
sudo tee /etc/systemd/system/moode-voz.service >/dev/null <<UNIT
[Unit]
Description=Mando musical por voz (M5Stack FIRE -> moOde)
After=network-online.target mpd.service
Wants=network-online.target

[Service]
User=$USUARIO
WorkingDirectory=$DIR
ExecStart=$DIR/.venv/bin/python $DIR/app.py
Restart=always
RestartSec=5

[Install]
WantedBy=multi-user.target
UNIT

echo "==> Actualización semanal de yt-dlp (YouTube cambia a menudo)"
sudo tee /etc/cron.weekly/moode-voz-ytdlp >/dev/null <<CRON
#!/bin/sh
$DIR/.venv/bin/pip install -q -U "yt-dlp[default]" && systemctl restart moode-voz
CRON
sudo chmod +x /etc/cron.weekly/moode-voz-ytdlp

sudo systemctl daemon-reload
sudo systemctl enable --now moode-voz
sleep 3
systemctl --no-pager --lines=5 status moode-voz || true

IP="$(hostname -I | awk '{print $1}')"
echo
echo "Listo. Prueba desde cualquier ordenador de casa:"
echo "  curl -X POST http://$IP:8080/texto -d 'pon la de frozen'"
echo "Y pon esta dirección en el firmware (include/config.h):  http://$IP:8080"
