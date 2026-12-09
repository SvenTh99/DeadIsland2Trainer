# Dead Island 2 Trainer – Unendlich Leben

Kleiner Trainer für **Dead Island 2** (PC): hält das Leben deiner Spielfigur auf dem Maximum.
Eine einzelne `.exe` (~175 KB), keine Installation, keine DLL-Injektion, keine veränderten Spieldateien.

> ⚠️ **Inoffizielles Fan-Projekt.** Nicht verbunden mit Dambuster Studios, Deep Silver oder PLAION und von
> ihnen weder unterstützt noch geprüft. „Dead Island“ ist eine Marke ihres jeweiligen Inhabers; der Name wird
> nur verwendet, um zu beschreiben, mit welchem Spiel der Trainer funktioniert. Das Repository enthält
> **keine** Dateien, Grafiken oder Code aus dem Spiel.
>
> Nur für das **Einzelspiel** gedacht. Nutzung auf eigene Gefahr – bitte nicht in Koop-Partien mit anderen
> einsetzen, die das nicht wollen.

## Download

Unter [Releases](../../releases) die Datei `DeadIsland2Trainer-…-win-x64.zip` herunterladen und entpacken.
Die `.exe` wird ausschließlich von GitHub Actions aus diesem Quellcode gebaut. Prüfen lässt sich das mit der
[GitHub CLI](https://cli.github.com):

```powershell
gh attestation verify .\DeadIsland2Trainer-v2.2.0-win-x64.zip --repo SvenTh99/DeadIsland2Trainer
```

**Virenscanner** melden Trainer oft als „HackTool“ oder „Riskware“, weil sie in fremden Prozessspeicher
schreiben. Wer der fertigen Datei nicht traut, baut selbst (siehe unten).

## Benutzung

1. `DeadIsland2Trainer.exe` starten und das Fenster offen lassen – vor oder nach dem Spiel.
2. Dead Island 2 starten und einen Spielstand laden. **Fertig:** Sobald deine Spielfigur im Spiel ist,
   schaltet der Trainer Unendlich Leben selbst ein (aufsteigender Dreiklang). Nach Tod, Schnellreise und
   Ladebildschirmen findet er die Spielfigur automatisch wieder.

Im Startbildschirm und Hauptmenü wartet der Trainer nur. Beenden: Fenster schließen – dabei werden alle
Änderungen zurückgenommen.

### Tasten

Die Tasten funktionieren auch, während das Spiel im Vordergrund ist.

| Taste | Funktion |
|---|---|
| `F5` | Unendlich Leben AN / AUS |
| `F1` | Jetzt suchen bzw. wieder einschalten (passiert im Spiel normalerweise von selbst) |
| `F8` | Manuelle Suche starten (im Spiel, bei vollem Leben) |
| `F2` | Manuelle Suche: Treffer eingesteckt (sofort drücken) |
| `F3` | Manuelle Suche: Leben ist gestiegen (Regeneration, Medkit, Essen) |
| `F4` | Manuelle Suche: Leben ist wieder ganz voll und steht still |
| `F6` | Schnellsuche mit gespeichertem Profil |
| `F9` | Datentyp Float/Integer umschalten (nur manuelle Suche) |

`F8` und `F6` fragen im Hauptmenü erst nach („Taste nochmal drücken“), damit nicht versehentlich im Menü
gesucht wird.

### Töne

| Ton | Bedeutung |
|---|---|
| aufsteigender Dreiklang | Unendlich Leben **AN** |
| zwei Töne abwärts | **AUS** |
| kurzer Piep | Schritt erledigt |
| hoher Doppelton | bereit für `F5` |
| tiefer Brummton | Hinweis im Trainer-Fenster lesen |

### Manuelle Suche (falls die Automatik nichts findet)

Der Trainer meldet das im Fenster. Dann **im Spiel**:

1. Bei **vollem** Leben `F8` drücken (Speicherabbild, dauert ein paar Sekunden).
2. **Treffer einstecken und sofort `F2`** drücken. Dabei möglichst nicht selbst schlagen oder sprinten –
   sonst sinkt auch die Ausdauer und sieht aus wie Leben.
3. Wächst das Leben nach: `F3`. Ist der Balken **wieder ganz voll und steht still**: `F4`.
4. Schritte 2–3 wiederholen, bis **„Bereit!“** erscheint (hoher Doppelton), dann `F5`.

Reihenfolge und Zeitpunkt sind unkritisch: Der Trainer beobachtet die Kandidaten zwischen den Tasten selbst.
Nach einer erfolgreichen manuellen Suche speichert er ein Profil für die Schnellsuche (`F6`).

## Wie es funktioniert

Dead Island 2 basiert auf der Unreal Engine 4.25. Der Trainer liest – wie gängige Modding-Werkzeuge – von
außen die Namen-Tabelle (`FNamePool`) und die Objektliste (`GUObjectArray`) aus dem Spielspeicher, sucht den
PlayerController, darüber deine Spielfigur und deren Komponenten und hält dort die Eigenschaft **`Health`**
auf `MaxHealth`. Gefunden wird alles **per Name**, nicht über feste Adressen – deshalb übersteht der Trainer
auch Spiel-Updates.

Zusätzlich:

- setzt er den Unverwundbar-Schalter der Engine (`bCanBeDamaged`) der eigenen Spielfigur,
- erkennt er versteckte Kopien des Lebenswerts und hält sie mit fest,
- prüft er vor jedem Schreiben, ob das Objekt noch existiert.

`F5` (AUS) und das Schließen des Fensters stellen alle Werte wieder her.

**Grenzen:** Nur die lokale Spielfigur (Solo bzw. Host), nicht Koop-Gäste. Ein einzelner Treffer, der mehr
als das *volle* Leben abzieht, kann theoretisch trotzdem tödlich sein.

## Wenn etwas nicht klappt

| Meldung / Problem | Lösung |
|---|---|
| „Kein Zugriff auf das Spiel (Fehler 5)“ | Trainer per Rechtsklick *als Administrator* starten |
| „Automatik nicht möglich“ | Manuelle Suche mit `F8` im Spiel |
| „Spielfigur gefunden, aber kein Leben-Wert erkannt“ | Manuelle Suche mit `F8` |
| „Nichts mehr übrig“ (manuelle Suche) | `F8` neu; `F2` sofort nach dem Treffer, `F4` nur bei ganz vollem Balken |
| Leben sinkt trotz „AN“ | `F5` aus, `F1`; sonst manuelle Suche |
| Schreibfehler im Fenster | Virenscanner blockiert – Ausnahme für den Ordner anlegen |

Jeder Lauf schreibt `DeadIsland2Trainer.log` neben die `.exe` (alle Meldungen plus eine Diagnose der
Unreal-Analyse). Für Fehlermeldungen bitte ein [Issue](../../issues) öffnen und das Log anhängen – vorher
kurz durchsehen, ob es etwas enthält, das du nicht teilen möchtest.

## Selbst bauen und testen

Gebaut wird mit clang/lld ohne Visual Studio, Windows SDK oder C-Runtime – unter Linux oder WSL:

```bash
sudo apt install clang lld llvm
./build.sh              # erzeugt DeadIsland2Trainer.exe
./tests/run_tests.sh    # Kerntests + End-to-End-Test gegen ein simuliertes Spiel
```

Die Tests laufen gegen ein simuliertes UE-4.25-Spiel (schrittweiser Start wie beim echten Spiel, versteckte
Kopie des Lebens, `bCanBeDamaged`) und steuern die echte Oberfläche über eine emulierte Win32-API.

| Datei | Inhalt |
|---|---|
| `src/ue.*` | Unreal-Analyse: FNamePool, GUObjectArray, Layout-Erkennung, Spielfigur → Health |
| `src/scanner.*` | Manuelle Wertesuche (Abbild, Filter, Beobachtung zwischen den Schritten) |
| `src/freezer.*` | Hintergrund-Thread zum Einfrieren; prüft vor jedem Schreiben, ob das Objekt noch lebt |
| `src/uobject.*` | PE-Parser, Erkennung von Unreal-Objekten (Profil) |
| `src/trainer_core.*` | Gemeinsame Ablauflogik (Profil, Schnellsuche, Freeze-Einträge) |
| `src/main_win.cpp` | Konsolenoberfläche, Hotkeys, Automatik, Überwachung, Logdatei |
| `src/platform_win.cpp`, `src/win32.h`, `src/rt_win.cpp` | Windows-Schicht ohne SDK und C-Runtime |
| `tests/` | Simuliertes Spiel, Kerntests, End-to-End-Test der Oberfläche |

Ein Tag `v*` (z. B. `git tag v2.2.0` und `git push origin v2.2.0`) baut über GitHub Actions automatisch das
Release-ZIP.

## Versionen

- **2.2** – Versteckte Kopien des Lebens werden erkannt und mit eingefroren; zusätzlich `bCanBeDamaged`;
  Werte wie `HealthFractionOnRevive` werden nicht mehr fälschlich eingefroren; bis zu 4096 Objekte je
  Spielfigur; ausführlichere Messwerte im Log.
- **2.1** – Namen-Tabelle wird laufend nachgeladen (behebt „namenlose“ Eigenschaften bei frühem Start);
  mehrere Unreal-Layouts; manuelle Suche robuster; Suche erst im Spiel, nicht im Menü.
- **2.0** – Automatik über die Unreal-Strukturen statt reiner Wertesuche.

## Lizenz

Copyright (C) 2026 SvenTh99

GPL-3.0-or-later, siehe [LICENSE](LICENSE).
