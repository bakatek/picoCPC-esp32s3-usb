#pragma once
// Liaison de commande avec la PicoCPC : port serie USB (CDC) de l'ESP32, vu par la PicoCPC en
// mode hote USB, relaye en TCP (port PICOLINK_PORT) pour les outils du PC.
void picolinkUsbInit();     // avant USB.begin() : ajoute l'interface CDC
void picolinkStart();       // apres le Wi-Fi : serveur TCP + tache de relais
const char* picolinkState();
