#pragma once
#include <stdint.h>
// Liaison de commande avec la PicoCPC : port serie USB (CDC) de l'ESP32, vu par la PicoCPC en
// mode hote USB, relaye en TCP (port PICOLINK_PORT) pour les outils du PC.
void picolinkUsbInit();     // avant USB.begin() : ajoute l'interface CDC
void picolinkStart();
extern volatile uint32_t g_beat;     // battement de la boucle principale (chien de garde, main.cpp)       // apres le Wi-Fi : serveur TCP + tache de relais
const char* picolinkState();

// Commandes de l'ESP32 lui-meme (page Fichiers) : la liaison est prise, le client TCP attend.
bool picolinkAcquire(uint32_t ms);                 // faux : liaison absente ou occupee
void picolinkRelease();
bool picolinkUp();                                 // port serie USB ouvert par la PicoCPC
bool picolinkSendLine(const char* line);           // ajoute \r\n
int  picolinkReadLine(char* buf, int sz, uint32_t ms);   // prochaine ligne « @R ... » (sans @R), -1 si delai
int  picolinkRead(uint8_t* buf, int n, uint32_t ms);     // n octets bruts (moins si delai)
bool picolinkWrite(const uint8_t* buf, int n, uint32_t ms);
