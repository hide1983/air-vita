# AirVita Pad (ESP32-S3)

**Français** · [English](README.en.md)

[☕ Soutenir le projet](https://buymeacoffee.com/hide1983)

Petit adaptateur branché sur **une seule prise USB** du Mac. Pour le Mac, c'est à la fois :

- une **manette PS4 filaire** (DualShock 4, Sony 054C:09CC) : la Vita lui envoie ses touches par le Wi-Fi ;
- une **carte réseau** : la carte a son **propre Wi-Fi**. En déplacement, sans box, la Vita s'y connecte et la recopie AirPlay passe aussi par la carte.

```
            ┌── carte réseau USB ──┐               ┌─ image et son AirPlay ─┐
Mac ── USB ─┤                      ├── ESP32-S3 ── Wi-Fi de la carte ── Vita
            └── manette PS4 ───────┘               └─ touches de la Vita ───┘
```

À la maison, la carte rejoint **aussi** ta box (les deux en même temps) : la Vita peut rester sur la box comme avant, la manette marche des deux côtés. Dans AirVita, la barre Wi-Fi sous le titre fait passer la Vita d'un réseau à l'autre.

Pas de Bluetooth, pas de plugin sur la Vita, rien à installer sur le Mac.

## Matériel

Une carte **ESP32-S3** avec USB natif : ESP32-S3-DevKitC-1, Waveshare ESP32-S3-Zero, Seeed XIAO ESP32S3, etc. (pas un ESP32 « classique », ni un C3/C6).

Carte testée : **ESP32-S3 Mini** (une seule prise USB-C, DEL RGB sur GPIO 21), [disponible ici](https://amzn.eu/d/0eFrbOGb).

## Installation avec l'assistant

L'assistant **Installer AirVita** (étape « Adaptateur AirVita Pad ») programme la carte :

1. Maintiens **BOOT** en branchant la carte au Mac, puis relâche (DevKitC à deux prises : prise **UART**, sans BOOT).
2. Wi-Fi de la **box** (2,4 GHz, facultatif) et Wi-Fi **de la carte** (nom et mot de passe, proposés par l'assistant), puis **Programmer l'adaptateur**.
3. Débranche la carte et rebranche-la par sa prise **USB**, sans BOOT.
4. Sur la Vita, ajoute une fois le Wi-Fi de la carte (Paramètres > Réseau > Paramètres Wi-Fi).

Les réglages Wi-Fi sont écrits dans un secteur à part (`avcfg`, à 0x290000) : **Changer seulement les réglages Wi-Fi** les modifie sans reprogrammer la carte ni réassocier la Vita.

**Partage Internet du Mac : laisse-le désactivé pour cette carte.** C'est la carte qui distribue les adresses sur son réseau :

| Appareil | Adresse |
|---|---|
| Mac (carte réseau USB) | 192.168.77.1 (sans passerelle : Internet reste sur son Wi-Fi) |
| Vita sur le Wi-Fi de la carte | 192.168.77.10 et suivantes |
| la carte elle-même | 192.168.77.254 |

## Programme (ESP-IDF)

Le code est dans `adapter/` (ESP-IDF 5.3, TinyUSB) :

| Fichier | Rôle |
|---|---|
| `airvita_pad.c` | USB (manette + carte réseau NCM), pont Ethernet USB ↔ Wi-Fi, point d'accès |
| `sta.c` | connexion à la box, réglages `avcfg` |
| `dhcp_server.c` | adresses du réseau de la carte |
| `pad.c` | protocole de la manette (UDP 47820/47821), rapports DualShock 4 |
| `netlog.c` | journal envoyé au Mac (UDP 47822) |
| `status.c` | voyant, ligne `AVPAD-STATUS` |

`adapter/prebuilt/airvita_pad.bin` est l'image complète (à écrire à 0x0), utilisée par `make_release.sh` quand ESP-IDF n'est pas installé. Pour la recompiler :

```
. ~/esp/esp-idf/export.sh        # ESP-IDF 5.3.x
cd AirVita/esp32-pad/adapter && idf.py build
```

Le dossier `airvita_pad/` contient l'ancien programme Arduino (box seulement, sans carte réseau ni Wi-Fi propre), gardé pour référence.

## Journal de la carte

La carte n'a pas de port série à côté de la manette et de la carte réseau : son journal arrive au Mac par le réseau USB (diffusion UDP, port 47822). Dans l'assistant : **Journal de la carte**. À la main :

```
nc -ukl 47822
```

Toutes les 3 s, une ligne `AVPAD-STATUS` résume l'état : box, Wi-Fi de la carte et appareils connectés, USB, Vita (`via=box` ou `via=own`). Toutes les 2 s, le débit dans chaque sens, les paquets perdus et les stations. Sur une DevKitC, le même journal sort aussi par la prise UART (115200 bauds).

## Voyant de la carte (DEL RGB : GPIO 21, 48 ou 38)

| Couleur | Signification |
|---|---|
| vert | la Vita envoie ses touches |
| bleu | prête |
| violet | pas reconnue par le Mac (prise USB ?) |
| rouge clignotant lent | box introuvable : nom erroné, réseau en 5 GHz seulement, ou trop loin |
| rouge clignotant rapide | mot de passe de la box refusé |

Le rouge ne s'affiche pas quand un appareil est connecté au Wi-Fi de la carte. Pour ne pas faire sauter l'image, la carte arrête aussi de chercher la box tant qu'une Vita est sur son Wi-Fi.

## Si la carte ne rejoint pas la box

- **Rouge clignotant rapide alors que le mot de passe est bon, avec une box Wi-Fi 7 (Freebox Ultra…)** : désactiver le Wi-Fi 7 (802.11be) dans l'interface de la box.
- **Rouge clignotant lent** : nom du Wi-Fi erroné, ou réseau seulement en 5 GHz.

Le Wi-Fi de la carte suit le canal de la box quand elle y est connectée.

## Qualité d'image sans box

Le débit dépend du Mac. Si l'image est pixelisée, le bouton **« Net · 30 »** d'AirVita demande 30 images/s au Mac : deux fois plus de données par image, au prix d'un peu de retard ; **« Réactif · 60 »** pour les jeux rapides.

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

L'adaptateur retient la **première Vita** qui lui parle et ignore les autres. Pour l'associer à une autre Vita : maintiens **BOOT** 3 secondes (carte branchée normalement). Son Wi-Fi est protégé en WPA2 par le mot de passe choisi dans l'assistant.
