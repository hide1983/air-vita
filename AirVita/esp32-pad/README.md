# AirVita Pad (ESP32-S3)

Petit adaptateur branché sur un port USB du Mac. Le Mac le voit comme une **manette PS4 filaire** (DualShock 4, Sony 054C:09CC). La Vita lui envoie ses touches par le **Wi-Fi** : plus de Bluetooth, plus de plugin manette sur la Vita, rien à installer sur le Mac.

```
Vita --Wi-Fi--> ESP32-S3 --USB--> Mac (manette PS4 filaire)
```

L'ESP32-S3 se connecte à ta box comme n'importe quel appareil : la Vita garde la recopie AirPlay du Mac en même temps.

## Matériel

Une carte **ESP32-S3** avec USB natif : ESP32-S3-DevKitC-1, Seeed XIAO ESP32S3, etc. (pas un ESP32 « classique », ni un C3/C6).

Sur la DevKitC-1, il y a deux prises USB-C :
- **UART** : pour téléverser le programme et voir ses messages ;
- **USB** : la prise « manette », à brancher au Mac.

## Installation (une seule fois)

1. Installe **Arduino IDE 2**, puis dans *Outils > Carte > Gestionnaire de cartes*, installe **esp32 par Espressif Systems** (version 3.x). S'il n'apparaît pas, ajoute dans *Réglages > URL de gestionnaire de cartes supplémentaires* : `https://espressif.github.io/arduino-esp32/package_esp32_index.json`
2. Ouvre `airvita_pad/airvita_pad.ino`.
3. Dans l'onglet `config.h`, mets le **nom et le mot de passe de ton Wi-Fi** (réseau 2,4 GHz, le même que la Vita).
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

(`pad=bt` pour revenir au Bluetooth.) Le menu d'AirVita affiche l'état de l'adaptateur ; le bouton **CHERCHER L'ADAPTATEUR** relance la recherche. Si la recherche échoue sur ton réseau, donne l'adresse de la carte : `pad_ip=192.168.x.x` (visible dans l'interface de ta box, nom `airvita-pad`).

Le plugin Bluetooth n'est plus nécessaire dans ce mode (tu peux le laisser installé).

## Voyant de la carte (si elle a une LED RGB)

| Couleur | Signification |
|---|---|
| rouge | pas connectée au Wi-Fi (vérifier `config.h`) |
| violet | Wi-Fi OK, mais pas reconnue par le Mac (prise USB native ?) |
| bleu | prête, en attente de la Vita |
| vert | la Vita envoie ses touches |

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
