#pragma once
// ============================================================
//  PicoCPC USB Bridge - configuration
// ============================================================

// --- Wi-Fi ----------------------------------------------------
// Si WIFI_SSID est vide, ou si la connexion echoue apres 15 s,
// l'ESP32 cree son propre reseau (point d'acces) :
//   SSID AP_SSID, mot de passe AP_PASS, page sur http://192.168.4.1/
#define WIFI_SSID   ""
#define WIFI_PASS   ""
#define AP_SSID     "PicoCPC-ESP32"
#define AP_PASS     "picocpc1234"      // 8 caracteres minimum
#define HOSTNAME    "picocpc"          // http://picocpc.local/ (mDNS)
#define TZ_INFO     "CET-1CEST,M3.5.0,M10.5.0/3"   // pour l'horodatage des fichiers

// --- Disque virtuel ---------------------------------------------
#define DISK_PART_LABEL   "disk"       // nom de la partition dans partitions.csv
#define VOLUME_LABEL      "PICOCPC"    // etiquette du volume FAT16
#define CACHE_BLOCKS      16           // blocs de 4 Ko en cache d'ecriture (en PSRAM)
#define FLUSH_IDLE_MS     400          // ecriture en flash apres 400 ms sans ecriture

// --- "Live" : remontage de la cle vers la PicoCPC ---------------
// Apres une modification faite depuis la page web, l'ESP32 se detache
// brievement du bus USB puis se rattache : la PicoCPC voit la cle
// retiree puis remise, et relit son contenu.
#define AUTO_REMOUNT      0            // 1 = automatique, 0 = bouton seulement
#define REMOUNT_DELAY_MS  2500         // delai apres la derniere modification
#define DETACH_MS         700          // duree du detachement USB

// --- Version -----------------------------------------------------
#define FW_VERSION        "1.11"        // affichee sur la page web et dans le nom des fichiers de release

// --- Diagnostic -----------------------------------------------------
// 0 = l'ESP32 se presente comme une cle USB seule (sans clavier/souris).
// Utile pour savoir si c'est le peripherique composite qui gene la PicoCPC.
#define ENABLE_HID        1

// --- Traceur serie (sortie serie de la PicoCPC) -------------------
// Cablage : TX de la PicoCPC -> GPIO SER_RX_PIN de l'ESP32, GND <-> GND (niveaux 3,3 V).
// Facultatif : GPIO SER_TX_PIN -> RX de la PicoCPC (envoi depuis la page).
// Valeurs par defaut ; modifiables depuis la page web (memorisees en flash).
#define SER_RX_PIN        18
#define SER_TX_PIN        17
#define SER_BAUD          115200
#define SER_BUF_SIZE      (4 * 1024 * 1024) // historique garde par l'ESP32 (PSRAM) : un dump complet doit tenir
#define SER_UART_RXBUF    32768        // tampon de reception du pilote UART (~280 ms a 921600 bauds)

// --- Bluetooth ----------------------------------------------------
#define BLE_PASSKEY       123456       // code a taper sur un clavier BT lors de l'appairage
