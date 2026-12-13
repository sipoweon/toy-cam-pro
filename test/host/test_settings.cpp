// PC-Test: alte Einstellungsblöcke (bis v13, 3 Looks, alte Rasternummern) -> aktueller Aufbau
#include <Preferences.h>

#include <cstddef>
#include <cstdio>
#include <cstring>

#include "settings.h"
// Alter Aufbau (v13) – unabhängig von settings.cpp nachgebaut
struct L13{char name[16];uint8_t d;int8_t b,c;uint8_t g,sh;bool al;};
struct S13{uint8_t version,format;L13 looks[3];uint8_t preset,density,feed,speed;bool mirror,flip;uint8_t light,lcd,proto;char addr[18];uint8_t at;char pname[24];uint8_t sd;bool fast;int8_t ev;uint8_t orient;bool snd;uint8_t mhz;};
static int fails=0;
#define CHECK(c) do{ if(!(c)){printf("FEHLER: %s (Zeile %d)\n",#c,__LINE__);fails++;} }while(0)
static void put(const S13& s,size_t len=sizeof(S13)){ g_nvsBlob.assign((const uint8_t*)&s,(const uint8_t*)&s+len); }
static void reset(){ settings::get()=Settings(); }
static void dump(){ auto&s=settings::get(); for(int i=0;i<kLooks;i++) printf("  [%d] %-12s %-10s b%d c%d g%d\n",i,s.looks[i].name,img::ditherName(s.looks[i].dither),s.looks[i].brightness,s.looks[i].contrast,s.looks[i].gamma10); printf("  preset %d format %d orient %d ev %d mhz %d addr %s dens %d\n",s.preset,(int)s.format,(int)s.orient,s.exposure,s.camMhz,s.printerAddr,s.density); }
int main(){
  static_assert(sizeof(S13)==sizeof(uint8_t)*2+3*22+4+2+3+18+1+24+6,"layout");
  { // A: Werks-Looks v13, Blue Noise angepasst, aktiv = Blue Noise
    S13 o{}; o.version=13; o.format=2; o.looks[0]={"Atkinson",0,0,1,12,1,true}; o.looks[1]={"Blue Noise",6,0,5,11,2,true}; o.looks[2]={"Halbton",7,1,0,13,0,true};
    o.preset=1; o.density=4; o.feed=60; o.speed=2; o.light=1; o.lcd=6; strcpy(o.addr,"AA:BB"); strcpy(o.pname,"MX06"); o.sd=1; o.ev=-2; o.orient=0; o.snd=false; o.mhz=16;
    put(o); reset(); settings::load(); puts("A"); dump(); auto&s=settings::get();
    CHECK(s.version==16); CHECK(!strcmp(s.looks[0].name,"Atkinson")); CHECK(!strcmp(s.looks[1].name,"Stucki"));
    CHECK(s.looks[2].dither==img::Dither::BlueNoise && s.looks[2].contrast==5); CHECK(s.looks[3].dither==img::Dither::Halftone);
    CHECK(s.preset==2); CHECK(s.format==Format::Wide); CHECK(s.density==4); CHECK(s.feedMm==8); CHECK(s.speed==Speed::Slow);
    CHECK(s.light==Light::Flash); CHECK(s.lcdLevel==6); CHECK(!strcmp(s.printerAddr,"AA:BB")); CHECK(!strcmp(s.printerName,"MX06"));
    CHECK(s.sdSave==SdSave::Photo); CHECK(s.exposure==0); CHECK(s.orient==Orient::Hoch); CHECK(!s.shutterSound); CHECK(s.camMhz==16); CHECK(!s.zoom);
    // gespeichert im neuen Aufbau und wieder lesbar
    settings::save(); CHECK(g_nvsBlob.size()==sizeof(Settings)); reset(); settings::load(); CHECK(settings::get().preset==2 && settings::get().looks[2].contrast==5);
  }
  { // B: v12, Floyd-St. (Werksname), eigener Name mit Sierra, Halbton; altes Format Vollbild (4), Quer rechts (2)
    S13 o{}; o.version=12; o.format=4; o.looks[0]={"Floyd-St.",1,2,0,12,1,true}; o.looks[1]={"Mein Look",5,-1,3,15,0,false}; o.looks[2]={"Halbton",7,1,0,13,0,true};
    o.preset=1; o.density=3; o.feed=80; o.speed=1; o.lcd=8; o.sd=2; o.orient=2; o.snd=true; o.mhz=20;
    put(o); reset(); settings::load(); puts("B"); dump(); auto&s=settings::get();
    CHECK(s.looks[1].dither==img::Dither::Stucki && !strcmp(s.looks[1].name,"Stucki") && s.looks[1].brightness==2);
    CHECK(s.looks[3].dither==img::Dither::Halftone);
    // feste Looks: Platz 2 ist Blue Noise, die Tonwerte des eigenen Looks bleiben
    CHECK(!strcmp(s.looks[2].name,"Blue Noise") && s.looks[2].dither==img::Dither::BlueNoise && s.looks[2].gamma10==15);
    CHECK(s.preset==2); CHECK(s.format==Format::Screen); CHECK(s.orient==Orient::Quer); CHECK(s.feedMm==5);
  }
  { // C: sehr alter, kurzer Block (v7, vor Belichtung/Ausrichtung) -> Standardwerte hinten
    S13 o{}; o.version=7; o.format=1; o.looks[0]={"Natürlich",0,0,0,12,1,true}; o.looks[1]={"Knackig",0,0,3,12,2,true}; o.looks[2]={"Retro",2,0,0,10,0,false};
    o.preset=2; o.density=3; o.feed=80; o.speed=1; o.lcd=8; o.sd=2;
    put(o,offsetof(S13,fast)); reset(); settings::load(); puts("C"); dump(); auto&s=settings::get();
    CHECK(s.version==16); CHECK(s.format==Format::Square); CHECK(s.orient==Orient::Quer); CHECK(s.camMhz==20); CHECK(s.shutterSound);
    CHECK(s.preset==0); CHECK(s.looks[0].contrast==0 && s.looks[2].dither==img::Dither::BlueNoise && s.looks[3].dither==img::Dither::Halftone);
  }
  { // D: kaputt / unbekannte Version -> Werkseinstellungen
    S13 o{}; o.version=3; put(o); reset(); settings::load(); CHECK(settings::get().version==16 && !strcmp(settings::get().looks[1].name,"Stucki"));
  }
  { // E: v14 mit eigenen Namen/Rastern -> feste Looks, Tonwerte bleiben; Belichtung startet bei 0
    Settings n; snprintf(n.looks[3].name,sizeof n.looks[3].name,"Halbton"); snprintf(n.looks[0].name,sizeof n.looks[0].name,"Mein Look");
    n.looks[0].dither=img::Dither::Bayer; n.looks[0].contrast=4; n.exposure=-1; n.shutterSound=3;
    n.version=14; n.feedMm=120;  // v14: Abreißrand in Punkten
    g_nvsBlob.assign((const uint8_t*)&n,(const uint8_t*)&n+sizeof n); reset(); settings::load(); auto&s=settings::get();
    CHECK(!strcmp(s.looks[3].name,"Halftone")); CHECK(!strcmp(s.looks[0].name,"Atkinson") && s.looks[0].dither==img::Dither::Atkinson && s.looks[0].contrast==4);
    CHECK(s.exposure==0); CHECK(s.shutterSound==3); CHECK(s.version==16); CHECK(s.feedMm==15);
  }
  { // F: v14 mit altem Standard 80 Punkte -> neuer Standard 5 mm; v15 bleibt wie gespeichert
    Settings n; n.version=14; n.feedMm=80;
    g_nvsBlob.assign((const uint8_t*)&n,(const uint8_t*)&n+sizeof n); reset(); settings::load(); CHECK(settings::get().feedMm==5);
    Settings m; m.feedMm=12; g_nvsBlob.assign((const uint8_t*)&m,(const uint8_t*)&m+sizeof m); reset(); settings::load(); CHECK(settings::get().feedMm==12);
  }
  { // G: v15 -> v16: das frühere freie Byte wird Auto-Aus (Standard 5 min), Rest bleibt
    Settings n; n.version=15; n.autoOffMin=1; n.feedMm=12; n.density=4;
    g_nvsBlob.assign((const uint8_t*)&n,(const uint8_t*)&n+sizeof n); reset(); settings::load(); auto&s=settings::get();
    CHECK(s.version==16); CHECK(s.autoOffMin==5); CHECK(s.feedMm==12); CHECK(s.density==4);
    Settings m; m.autoOffMin=30; g_nvsBlob.assign((const uint8_t*)&m,(const uint8_t*)&m+sizeof m); reset(); settings::load(); CHECK(settings::get().autoOffMin==30);
    CHECK(settings::autoOffIndex(0)==0); CHECK(settings::autoOffIndex(7)==2); CHECK(!strcmp(settings::autoOffName(4),"30 min"));
  }
  printf("Migration: %d Fehler\n",fails); return fails!=0;
}
