#pragma once
#include <Arduino.h>

// Traceur serie : l'UART1 de l'ESP32 ecoute la sortie serie (TX) de la PicoCPC.
// Les octets recus sont gardes dans un tampon circulaire (PSRAM) et diffuses
// en temps reel a la page web par WebSocket.
//   cablage par defaut : TX PicoCPC -> GPIO 18 (RX) ; GPIO 17 (TX) -> RX PicoCPC (facultatif) ; GND commun
void serBegin();                               // lit la configuration (flash) et ouvre l'UART
void serPoll();                                // a appeler souvent : vide le FIFO de l'UART dans le tampon
// copie les octets a partir de la position absolue pos (ajustee si deja ecrasee) ; met pos a jour
size_t serRead(uint32_t& pos, uint8_t* out, size_t max);
uint32_t serTotal();                           // nombre d'octets recus (position absolue de fin)
uint32_t serStart();                           // plus ancienne position encore disponible
void serClear();
size_t serWrite(const uint8_t* d, size_t n);   // envoi vers la PicoCPC (si une broche TX est definie)
String serCfgJson();
// retourne "" si ok, sinon le message d'erreur
String serSetCfg(bool on, uint32_t baud, int rx, int tx, bool inv);
