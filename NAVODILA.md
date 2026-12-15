# PowerGuard — navodila za uporabo

Naprava izgleda kot navadna WiFi vtičnica. Vtakneš jo med zidno vtičnico in
napravo, ki jo želiš varovati (npr. domači strežnik, kamero, luč). Ves čas
preverja, ali je nastavljeni cilj (spletna stran ali lokalni strežnik)
dosegljiv. Če ta predolgo ne odgovarja, naprava sama za nekaj časa izklopi
in nato spet vklopi napajanje — kot da bi nekdo fizično izklopil in vklopil
vtikač. Namen je, da ne rabiš UPS-a ali ročnega posredovanja, kadar se nekaj
zatakne.

## ⚠️ Pred prvo uporabo

- **Prvi test vedno brez priklopa na elektriko / brez prave naprave zraven.**
  Preveri samo, da se naprava normalno zažene in da konfiguracijski portal
  deluje.
- Ko je enkrat vtaknjena v zid in nanjo priklopljen pravi aparat, se
  izklop/vklop dogaja **avtomatsko in brez opozorila** — ne vtikaj vanjo
  ničesar, kar ne prenese nenadnega izklopa napajanja (npr. nekaj, kar bi se
  pokvarilo, če se ugasne med pisanjem na disk).

## 1. Prva nastavitev (ko napravo prvič vklopiš)

1. Vtakni napravo v vtičnico (brez priklopljenega aparata nanjo, za prvi test).
2. Na telefonu/računalniku odpri seznam WiFi omrežij in poišči omrežje, ki se
   imenuje **`ESP-PowerGuard-Setup`**. Poveži se nanj, geslo je `nastavitev`.
3. Samodejno (ali ročno v brskalniku na `192.168.4.1`) se odpre stran z
   nastavitvami. Izpolni:
   - **WiFi omrežje in geslo** — tvoje domače omrežje, na katerega naj se
     naprava poveže.
   - **Ping cilj** — domena ali IP naslov, ki ga naj naprava redno preverja
     (npr. naslov domačega strežnika).
   - **Ime te enote** — kratko ime brez presledkov in šumnikov (npr.
     `guard_garaza`). To ime bo naprava uporabljala tudi zase na omrežju.
   - **API ključ** — poljubno geslo, ki ga bo zahtevala telefonska aplikacija
     za ročni reset. **Ne pusti praznega**, drugače lahko kdorkoli na istem
     omrežju sproži reset brez gesla.
   - **Timeout pred power-cyclom (s)** — koliko sekund mora biti cilj
     nedosegljiv, preden naprava izklopi napajanje (privzeto 120s).
   - **Trajanje izklopa (s)** — koliko sekund ostane napajanje izklopljeno
     (privzeto 15s).
   - **Čas po vklopu pred novim nadzorom (s)** — koliko časa po vklopu
     naprava počaka, preden spet začne presojati (daj dovolj časa, da se
     varovani aparat v celoti zažene — privzeto 180s/3 min).
4. Shrani. Naprava se poveže na domače omrežje in začne delovati.

## 2. Ponovno odpiranje nastavitev

Če želiš kasneje kaj spremeniti (npr. drugo WiFi omrežje ali drug cilj):

- Izklopi napravo iz vtičnice.
- Na ohišju je fizični gumb (isti, ki je bil prej namenjen vklopu/izklopu
  prek telefona). **V prvih 5 sekundah po ponovnem priklopu** ga pridrži —
  LED bo med tem hitro utripala kot znak, da je čas za to.
- Odpre se spet `ESP-PowerGuard-Setup` omrežje, kot pri prvi nastavitvi.

## 3. Telefonska aplikacija

Aplikacija je ena spletna stran (brez prenosa iz trgovine), ki jo lahko
dodaš na domači zaslon telefona:

1. Odpri stran aplikacije v brskalniku (na istem WiFi omrežju kot naprave!).
2. Na dnu desno pritisni **+** in dodaj napravo:
   - **Prikazano ime** — poljubno, samo zate (npr. "Strežnik - garaža").
   - **Naslov** — ime, ki si ga nastavil zgoraj, s pripisom `.local`
     (npr. `guard_garaza.local`). **Če to na tvojem telefonu ne deluje**
     (pogosto na iPhone-u), namesto tega vnesi IP naslov naprave — najdeš ga
     na ruterju ali v nastavitvenem portalu naprave.
   - **API ključ** — isti ključ, ki si ga nastavil zgoraj.
3. Kartica naprave pokaže barvno stanje:
   - 🟢 **V redu** — vse normalno, cilj dosegljiv.
   - 🔴 **IZKLOP** — naprava je ravno sredi power-cycla (napajanje izklopljeno).
   - 🟡 **ZAGANJA SE** — napajanje je nazaj vklopljeno, naprava čaka, da se
     varovani aparat v celoti zažene.
   - ⚪ **NEDOSEGLJIVA** — aplikacija ne more doseči same PowerGuard enote
     (ni na istem omrežju, ali je brez WiFi povezave).
4. Gumb **"Ročni reset"** na kartici sproži power-cycle takoj, ročno — enako,
   kot bi ga sprožila sama naprava ob izgubi povezave.

## 4. Pogoste težave

- **Aplikacija kaže "NEDOSEGLJIVA", čeprav je naprava prižgana** — preveri,
  da je telefon na istem WiFi omrežju kot naprava, in poskusi IP naslov
  namesto `.local` imena.
- **Naprava se nenehno izklaplja in vklaplja v krogu** — nastavljen cilj
  verjetno sploh ni dosegljiv (napačna domena/IP) ali pa je čas po vklopu
  prekratek za zagon varovanega aparata — podaljšaj "Čas po vklopu pred
  novim nadzorom".
- **Gumb za ponastavitev ne odpre portala** — gumb je treba pridržati v
  prvih 5 sekundah po priklopu, ne kadarkoli med delovanjem.
