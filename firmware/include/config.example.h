// Copia este archivo como "config.h" (en esta misma carpeta) y rellena tus datos.
// config.h no se sube a git, así tu contraseña del Wi-Fi no acaba en GitHub.
#pragma once

#define WIFI_SSID     "NombreDeTuWifi"
#define WIFI_PASSWORD "ContraseñaDeTuWifi"

// Dirección del servidor que corre en la Raspberry Pi con moOde.
// Puedes usar la IP (más fiable) o el nombre .local
#define SERVER_URL    "http://192.168.1.50:8080"

// Segundos máximos de grabación mientras se mantiene pulsado el botón A.
// Se graba en la PSRAM del FIRE (32 KB por segundo): 20 s ocupan 640 KB.
#define MAX_RECORD_SECONDS 20
