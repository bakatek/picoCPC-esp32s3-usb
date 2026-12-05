#pragma once
#include <Arduino.h>

// Evenement d'entree venant d'un clavier/souris Bluetooth (traite dans loop())
struct InputEvt {
  uint8_t type;      // 1 = clavier (d[0..7] = rapport boot), 2 = souris (d[0]=boutons, d[1]=dx, d[2]=dy, d[3]=molette),
                     // 3 = manette (d[0]=x, d[1]=y : -127..127, d[2]=croix 0-7 ou 8, d[3]=boutons 1-8)
  uint8_t d[8];
};

void bleBegin();
void bleScan();
void bleConnect(const String& addr);
void bleForget(const String& addr);
String bleJson();                       // etat pour la page web
bool blePop(InputEvt& e);               // vrai si un evenement etait en attente
