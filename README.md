# InfoSemC-IoT
1. Podešavanja na vrhu


#define SAMPLE_RATE 16000
#define SAMPLES 1024
#define BIN_HZ ((float)SAMPLE_RATE / SAMPLES)


Mikrofon uzorkuje 16000 puta u sekundi, a obrađuje po 1024 uzorka odjednom, što je 64 ms zvuka. `BIN_HZ` je 15,625 Hz i govori koliko "široko" je jedno polje u FFT-u. To je rezolucija: ne možemp da razlikujemo frekvencije bliže od toga (zato kasnije radimo interpolaciju).

Ispod toga su pragovi za odluku: 165 Hz i 255 Hz za granice muško/žensko/dete, i pragovi za detekciju govora.

2. Nizovi


int32_t raw[SAMPLES];   // sirovo iz mikrofona
float sig[SAMPLES];     // očišćen signal
float vReal[SAMPLES];   // FFT ulaz/izlaz
float vImag[SAMPLES];


Koristi se `float` umesto `double` jer ESP32 ima hardver samo za float. Double bi bio mnogo sporiji i okvir bi se obrađivao duže nego što traje, pa bi se gubio zvuk.

3. setupI2S()

Podešava ESP32 da bude "master" koji prima podatke sa mikrofona preko I2S-a: 16 kHz, 32-bitni okviri, samo levi kanal (zato je L/R na GND). Ima 16 DMA bafera po 256 uzoraka, to je rezerva u koju mikrofon stalno upisuje dok procesor računa FFT. Bez toga bi se zvuk gubio.

4. readFrame(): priprema signala


sig[i] = (float)(raw[i] >> 14);

Mikrofon šalje 24-bitnu vrednost u 32-bitnoj reči. Pomeranje za 14 bita daje brojeve prijatnog opsega.


sig[i] -= mean;

Oduzimanje proseka uklanja DC offset, pa signal osciluje oko nule. Bez toga bi RMS i FFT imali veliku lažnu komponentu na 0 Hz.

Na kraju se računa RMS (koren proseka kvadrata), to je mera jačine zvuka u tom okviru.

5. computeSpectrum(): FFT

Signal ide u FFT, ali prvo kroz Hamming prozor. FFT pretpostavlja da se okvir ponavlja unedogled, pa nagli rez na ivicama pravi lažne frekvencije ("curenje spektra"). Prozor glatko stišava ivice okvira. Posle FFT-a complexToMagnitude() pretvara kompleksne brojeve u jačinu po frekvenciji.

Jedan okvir je jedan stupac spektrograma. Niz okvira kroz vreme je spektrogram.

6. speechRatio(): sličnost govoru

Sabira energiju u opsegu 80 do 4000 Hz i deli sa ukupnom energijom. Govor ima većinu energije u tom opsegu, a šištanje, šum ventilatora i brujanje imaju mnogo energije i izvan njega. Ako je udeo manji od 70%, okvir se ne računa kao govor.

7. estimateF0(): 

Zvučni glasovi (samoglasnici) imaju osnovnu frekvenciju F0 i njene umnoške: 2·F0, 3·F0 i tako dalje. Problem je što je ponekad drugi harmonik jači od osnovnog, pa običan "najjači vrh" pokaže pogrešnu frekvenciju.

Zato se koristi Harmonic Product Spectrum:


h = vReal[i] * vReal[2*i] * vReal[3*i];


Za svaku kandidat frekvenciju `i` množe se magnitude na `i`, `2i` i `3i`. Ako je `i` stvarna osnovna frekvencija, sva tri mesta imaju jak harmonik i proizvod je veliki. Ako nije, bar jedno od njih je slabo i proizvod pada. Traži se samo u opsegu 75 do 500 Hz, jer je to opseg ljudskog govora.

Prominence je odnos najvišeg vrha i proseka u tom opsegu. Veliki broj znači da postoji jasan ton (zvučni govor), a mali znači da je spektar raštrkan kao kod šuma.

Parabolična interpolacija provlači parabolu kroz vrh i dva suseda i računa gde je pravi maksimum između binova. Tako dobiješ npr. 123 Hz umesto da se zaglaviš na 125 ili 109.

8. loop(): sklapanje svega

Za svaki okvir:
1. pročita se zvuk i izračuna RMS
2. FFT
3. proveri se tri uslova: dovoljno glasno (RMS iznad praga), liči na govor (speechRatio) i ima jasan ton (prominence)
4. ako su sva tri ispunjena, u f0Hist ide izmerena F0, a inače 0

Na svakih 16 okvira (oko 1 sekunda) zove se decide().

9. decide(): konačna odluka

- Ako je manje od 5 okvira imalo govor, ispiše NIJE.
- Inače se sortiraju sve izmerene F0 vrednosti i uzme se medijana. Medijana je otporna na pojedinačne greške (npr. jedan okvir gde je HPS pogodio pogrešnu oktavu), a običan prosek bi se pokvario.
- Zatim: ispod 165 Hz je MUSKO, od 165 do 255 je ZENSKO, a iznad je DETE.

10. setup(): kalibracija

Prvih 16 okvira (oko sekunda) sluša tišinu i računa prosečnu jačinu buke. Prag govora se postavlja na buka * 3 + 20. Zato prvu sekundu treba biti tih: prag se prilagođava tvojoj sobi i mikrofonu, pa ne moraš ručno da ga podešavaš.

