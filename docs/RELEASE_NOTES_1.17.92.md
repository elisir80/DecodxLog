# DecoDXLog 1.17.92

## English

Changes since 1.17.91:

- **Safer serial CAT setup.** The Radio (CAT) page now shows Hamlib's serial
  defaults and supported settings for the selected radio. Automatic baud rate
  is available alongside explicit manual rates; a verified rate is remembered
  for the active station profile, radio model and serial port.
- **More reliable radio discovery.** Automatic checks read the dial on the
  selected port without changing radio mode, VFO or PTT. “Find the radio” can
  inspect available ports, skips reserved devices, and can be cancelled without
  replacing the saved profile. A successful discovery keeps the profile in
  Auto while reusing the verified rate for the initial connection.
- **Clearer serial-line ownership.** The setup page reports when DTR or RTS is
  controlled by PTT, hardware flow control or the Hamlib driver. It warns about
  conflicting settings and provides a one-click reset to the selected model's
  serial defaults.
- **Data-mode compatibility.** For a locally controlled radio, DecoDXLog now
  checks the Hamlib mode list and can use the supported USB or LSB equivalent
  when the radio does not expose a matching data-mode alias. For example, a
  PKTUSB request can use USB on a radio that only supports the voice sideband.
  Unknown external rigctld models keep the existing conservative handling.
- **Reserved serial-port matching.** Device aliases are normalized when
  comparing reserved and available serial ports, including macOS device paths,
  so discovery does not reopen a port already assigned to another function.
- **macOS CAT executable lookup.** When DecoDXLog is started outside a shell,
  it also checks the standard Homebrew and MacPorts locations for `rigctld`.

## Italiano

Modifiche rispetto alla 1.17.91:

- **Configurazione CAT seriale più sicura.** La pagina Radio (CAT) mostra ora i
  parametri seriali predefiniti e le impostazioni supportate da Hamlib per la
  radio selezionata. Alla velocità manuale si affianca la modalità automatica;
  una velocità verificata viene ricordata per profilo stazione, modello radio e
  porta seriale.
- **Ricerca della radio più affidabile.** La verifica automatica legge la
  frequenza sulla porta selezionata senza cambiare modo, VFO o PTT. «Cerca la
  radio» può esaminare le porte disponibili, salta quelle riservate e può essere
  annullato senza sostituire il profilo salvato. Dopo aver trovato la radio, il
  profilo resta in modalità Auto e la connessione iniziale riutilizza la
  velocità verificata.
- **Gestione più chiara delle linee seriali.** La pagina di configurazione
  indica se DTR o RTS sono controllati dal PTT, dal controllo di flusso hardware
  o dal driver Hamlib. Segnala le impostazioni in conflitto e permette di
  ripristinare con un clic i parametri seriali predefiniti del modello scelto.
- **Compatibilità dei modi dati.** Per una radio controllata localmente,
  DecoDXLog consulta l'elenco dei modi Hamlib e può usare l'equivalente USB o
  LSB supportato quando la radio non espone l'alias del modo dati richiesto.
  Per esempio, una richiesta PKTUSB può usare USB su una radio che supporta
  soltanto la banda laterale fonia. Per un modello esterno di rigctld non noto
  resta il comportamento prudente già esistente.
- **Confronto delle porte seriali riservate.** Gli alias dei dispositivi
  vengono normalizzati nel confronto tra porte disponibili e riservate,
  compresi i percorsi macOS, evitando di riaprire una porta assegnata a un'altra
  funzione.
- **Ricerca di Hamlib su macOS.** Quando DecoDXLog viene avviato fuori dal
  terminale, controlla anche i percorsi standard di Homebrew e MacPorts per
  trovare `rigctld`.
