#pragma once
/*
 * AirVita Pad - réglages à modifier avant de téléverser le programme.
 */

/* Ton réseau Wi-Fi (le même que celui de la Vita et du Mac).
 * Inutile si la carte est programmée par l'assistant « Installer AirVita » :
 * il écrit le Wi-Fi dans la carte (secteur « avcfg » de partitions.csv).
 * L'ESP32-S3 ne sait se connecter qu'en 2,4 GHz, comme la Vita. */
#define WIFI_SSID     "NomDeTonWifi"
#define WIFI_PASSWORD "MotDePasseDuWifi"

/* Nom affiché sur la Vita */
#define PAD_NAME "AirVita Pad"

/* Ports réseau (à garder identiques à ceux d'AirVita) */
#define PAD_DATA_PORT      47820   /* touches envoyées par la Vita */
#define PAD_DISCOVERY_PORT 47821   /* recherche de l'adaptateur par la Vita */

/* Sans message de la Vita pendant ce temps, toutes les touches sont relâchées.
 * La Vita envoie 100 paquets par seconde : un trou plus court (Wi-Fi chargé par
 * la recopie) garde la touche appuyée au lieu de la relâcher puis la rappuyer. */
#define PAD_FAILSAFE_MS 900

/* Bouton BOOT de la carte : le maintenir 3 s oublie la Vita associée */
#define PAD_RESET_PIN 0

/* Voyant RGB : GPIO 48 sur la DevKitC-1 v1.0, 38 sur la v1.1, 21 sur la
 * Waveshare ESP32-S3-Zero (les trois sont essayés). Sur beaucoup de copies de
 * la DevKitC, il ne s'allume qu'une fois les pastilles « RGB » soudées.
 * Mettre -1 pour ne pas utiliser une de ces broches. */
/* #define PAD_LED_PIN  48 */
/* #define PAD_LED_PIN2 38 */
/* #define PAD_LED_PIN3 21 */
