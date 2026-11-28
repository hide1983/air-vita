#pragma once
/*
 * AirVita Pad - réglages à modifier avant de téléverser le programme.
 */

/* Ton réseau Wi-Fi (le même que celui de la Vita et du Mac).
 * L'ESP32-S3 ne sait se connecter qu'en 2,4 GHz, comme la Vita. */
#define WIFI_SSID     "NomDeTonWifi"
#define WIFI_PASSWORD "MotDePasseDuWifi"

/* Nom affiché sur la Vita */
#define PAD_NAME "AirVita Pad"

/* Ports réseau (à garder identiques à ceux d'AirVita) */
#define PAD_DATA_PORT      47820   /* touches envoyées par la Vita */
#define PAD_DISCOVERY_PORT 47821   /* recherche de l'adaptateur par la Vita */

/* Sans message de la Vita pendant ce temps, toutes les touches sont relâchées */
#define PAD_FAILSAFE_MS 400

/* Bouton BOOT de la carte : le maintenir 3 s oublie la Vita associée */
#define PAD_RESET_PIN 0
