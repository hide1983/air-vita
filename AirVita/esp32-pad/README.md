# AirVita Pad (ESP32-S3)

**Français** · [English](README.en.md)

[☕ Soutenir le projet](https://buymeacoffee.com/hide1983)

Petit adaptateur branché sur un port USB du Mac. Le Mac le voit comme une **manette PS4 filaire** (DualShock 4, Sony 054C:09CC). La Vita lui envoie ses touches par le **Wi-Fi** : plus de Bluetooth, plus de plugin manette sur la Vita, rien à installer sur le Mac.

```
Vita --Wi-Fi--> ESP32-S3 --USB--> Mac (manette PS4 filaire)
```

L'ESP32-S3 se connecte à ta box comme n'importe quel appareil : la Vita garde la recopie AirPlay du Mac en même temps.

## Matériel

Une carte **ESP32-S3** avec USB natif : ESP32-S3-DevKitC-1, Waveshare ESP32-S3-Zero, Seeed XIAO ESP32S3, etc. (pas un ESP32 « classique », ni un C3/C6).

Carte testée : **ESP32-S3 Mini** (une seule prise USB-C, DEL RGB sur GPIO 21), [disponible ici](https://amzn.eu/d/0eFrbOGb).

Sur la DevKitC-1, il y a deux prises USB-C :
- **UART** : pour téléverser le programme et voir ses messages ;
- **USB** : la prise « manette », à brancher au Mac.

## Installation avec l'assistant (le plus simple)

L'assistant **Installer AirVita** (étape « Manette Wi-Fi ») programme la carte tout seul :

1. Branche la prise **UART** de la carte au Mac (carte à une seule prise : maintiens **BOOT** en la branchant).
2. Choisis le port, tape le nom et le mot de passe du Wi-Fi (2,4 GHz), clique **Programmer l'adaptateur**.
3. Branche ensuite la prise **USB** au Mac. L'assistant règle aussi la Vita sur `pad=wifi` si elle est joignable.

Le Wi-Fi est écrit dans un petit secteur à part (`avcfg`, à 0x290000, voir `partitions.csv`) : pour changer de box, **Changer seulement le Wi-Fi** suffit, sans reprogrammer ni réassocier la Vita. L'assistant contient le programme compilé et `esptool` (ajoutés par `make_release.sh`, qui télécharge `arduino-cli` et le support ESP32 si besoin ; `PAD_FIRMWARE=OFF` pour s'en passer).

## Installation à la main (Arduino IDE)

1. Installe **Arduino IDE 2**, puis dans *Outils > Carte > Gestionnaire de cartes*, installe **esp32 par Espressif Systems** (version 3.x). S'il n'apparaît pas, ajoute dans *Réglages > URL de gestionnaire de cartes supplémentaires* : `https://espressif.github.io/arduino-esp32/package_esp32_index.json`
2. Ouvre `airvita_pad/airvita_pad.ino`.
3. Dans l'onglet `config.h`, mets le **nom et le mot de passe de ton Wi-Fi** (réseau 2,4 GHz, le même que la Vita). Ils servent tant que l'assistant n'a pas écrit de Wi-Fi dans la carte. Le fichier `partitions.csv` du dossier est pris automatiquement.
4. Menu *Outils* :
   - Carte : **ESP32S3 Dev Module** (ou le modèle exact de ta carte)
   - USB Mode : **USB-OTG (TinyUSB)**
   - USB CDC On Boot : **Disabled**
5. Branche la prise **UART** au Mac, choisis son port, clique **Téléverser**.
   - Carte avec une seule prise USB (XIAO…) : maintiens **BOOT**, branche la carte, relâche BOOT, choisis le port, téléverse, puis appuie sur **RESET**. Pour la reprogrammer plus tard, refais la même manœuvre.
6. Branche la prise **USB** (native) au Mac. Le Mac doit voir une « Wireless Controller » (Réglages Système > Manettes de jeu, ou Informations système > USB).

## Sur la Vita

Dans `ux0:data/AirVita/config.txt` :

```
pad=wifi
```

(`pad=bt` pour revenir au Bluetooth.) Le menu d'AirVita affiche l'état de l'adaptateur dans la tuile **ADAPTATEUR WI-FI** ; la toucher relance la recherche. Si la recherche échoue sur ton réseau, donne l'adresse de la carte : `pad_ip=192.168.x.x` (visible dans l'interface de ta box, nom `airvita-pad`).

Le plugin Bluetooth n'est plus nécessaire dans ce mode (tu peux le laisser installé).

## Voyant de la carte (si elle a une LED RGB : GPIO 48, 38 ou 21)

| Couleur | Signification |
|---|---|
| rouge clignotant lent | Wi-Fi introuvable : nom erroné, réseau en 5 GHz seulement, ou trop loin |
| rouge clignotant rapide | mot de passe Wi-Fi refusé |
| rouge fixe | pas (encore) connectée au Wi-Fi ; au bout de 20 s, la carte réessaie avec une puissance d'émission réduite (utile pour les petites cartes comme l'ESP32-S3-Zero) |
| violet | Wi-Fi OK, mais pas reconnue par le Mac (prise USB native ?) |
| bleu | prête, en attente de la Vita |
| vert | la Vita envoie ses touches |

## Si la carte ne se connecte pas au Wi-Fi

- **Rouge clignotant rapide alors que le mot de passe est bon, avec une box Wi-Fi 7 (Freebox Ultra…)** : dans l'interface de la box, désactiver le Wi-Fi 7 (802.11be). Vérifié avec une Freebox Ultra. Autre solution : un réseau 2,4 GHz à part, en WPA2 – AES.
- **Rouge clignotant lent** : nom du Wi-Fi erroné, ou réseau seulement en 5 GHz.

## Correspondance des touches

| Vita | Manette PS4 |
|---|---|
| ✕ ○ □ △, croix, sticks | identiques |
| L / R | L1 / R1 |
| pavé arrière haut gauche / droite | L2 / R2 |
| pavé arrière bas gauche / droite | L3 / R3 |
| SELECT / START | SHARE / OPTIONS |
| bouton HOME du menu | PS |
| bouton CAPTURE du menu | clic du pavé tactile |

Les options L↔ZL / R↔ZR du menu échangent L1↔L2 / R1↔R2.

## Sécurité

L'adaptateur retient la **première Vita** qui lui parle et ignore les autres. Pour l'associer à une autre Vita : maintiens **BOOT** 3 secondes (carte alimentée).

## Dépannage

Les messages de la carte s'affichent dans *Outils > Moniteur série* (115200 bauds, prise UART) : connexion Wi-Fi, recherches de la Vita, demandes du Mac (`feature 0x..`), compteurs de paquets.

Une touche maintenue reste appuyée : la Vita envoie son état 100 fois par seconde, et la carte ne relâche tout qu'après 900 ms sans message (`PAD_FAILSAFE_MS` dans `config.h`). La ligne `AVPAD-STATUS` donne `gaps` (silences de plus de 100 ms) et `maxgap` (le plus long, en ms) : si `maxgap` dépasse 900, le Wi-Fi est trop chargé (rapproche la Vita de la box, ou baisse la qualité de la recopie).
