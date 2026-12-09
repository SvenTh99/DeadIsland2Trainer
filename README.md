# Dead Island 2 Trainer – Unendlich Leben (v2.2)

Kleiner Trainer (eine `.exe`, ~175 KB, keine Installation), der dein Leben in Dead Island 2 auf dem Maximum hält.

## Benutzung

1. `DeadIsland2Trainer.exe` starten (Doppelklick) und das Fenster offen lassen – vor oder nach dem Spiel,
   egal.
2. Dead Island 2 starten und einen Spielstand laden – **fertig.** Im Startbildschirm und Hauptmenü wartet
   der Trainer nur still. Sobald deine Spielfigur im Spiel ist, schaltet er Unendlich Leben von selbst ein
   (aufsteigender Dreiklang). Nach Tod, Schnellreise und Ladebildschirmen findet er die neue Spielfigur
   automatisch wieder.

`F5` schaltet aus und wieder ein, `F1` sucht sofort (z. B. nach `F5` = aus).

Zusätzlich zum Einfrieren des Lebens setzt der Trainer den eingebauten Unverwundbar-Schalter der Unreal Engine
(`bCanBeDamaged`) der eigenen Spielfigur. `F5` (AUS) und das Schließen des Trainer-Fensters stellen ihn wieder her.

### Wie die Automatik funktioniert

Dead Island 2 ist ein Unreal-Engine-4.25-Spiel. Der Trainer liest – wie Modding-Werkzeuge (UE4SS, Dumper) – die
Namen-Tabelle (`FNamePool`) und die Liste aller Objekte (`GUObjectArray`) aus dem Spielspeicher, sucht den
PlayerController, darüber deine Spielfigur und alles, was ihr gehört (Komponenten, Attribut-Sets), und friert
dort die Eigenschaft **`Health`** ein – gefunden **per Name**, nicht über feste Adressen. Deshalb funktioniert
das auch nach Spiel-Updates. Das Maximum (`MaxHealth`) wird mitgelesen und als Zielwert verwendet.
Dabei wird nichts in das Spiel geladen (keine DLL) und keine Spieldatei verändert.

## Falls die Automatik nichts findet: manuelle Suche

Der Trainer meldet das im Fenster. Dann **im Spiel**:

1. Bei **vollem** Leben `F8` drücken (Speicherabbild, dauert ein paar Sekunden).
2. **Treffer einstecken und sofort `F2`** drücken. Dabei möglichst nicht selbst schlagen oder sprinten
   (sonst sinkt auch die Ausdauer und sieht aus wie Leben).
3. Wächst das Leben nach: `F3`. Ist der Balken **wieder ganz voll und steht still**: `F4`.
4. Schritte 2–3 wiederholen, bis **„Bereit!“** erscheint (hoher Doppelton), dann `F5`.

Die Reihenfolge und der genaue Zeitpunkt sind unkritisch: Der Trainer beobachtet die Kandidaten zwischen den
Tasten selbst (kleinster/größter Wert seit dem letzten Schritt), und `F4` prüft „voll und stillstehend“ neu,
statt mit einem alten Wert zu vergleichen. Nach einer manuellen Suche wird ein Profil gespeichert
(Rückfall, `F6`).

## Tasten

| Taste | Funktion |
|---|---|
| `F1` | Jetzt suchen / wieder einschalten (passiert im Spiel normalerweise von selbst) |
| `F5` | Unendlich Leben AN / AUS |
| `F8` | Manuelle Suche starten (im Spiel, bei vollem Leben) |
| `F2` | Treffer eingesteckt (sofort drücken) |
| `F3` | Leben ist gestiegen (Regeneration, Medkit, Essen) |
| `F4` | Leben ist wieder ganz voll und steht still |
| `F6` | Schnellsuche mit gespeichertem Profil |
| `F9` | Datentyp Float/Integer (nur manuelle Suche) |

Die Tasten funktionieren auch, während das Spiel im Vordergrund ist. Beenden: Fenster schließen.
`F8`/`F6` im Hauptmenü fragen erst nach („Taste nochmal drücken“), damit nicht versehentlich im Menü
gesucht wird.

## Töne

- aufsteigender Dreiklang: Unendlich Leben **AN**
- zwei Töne abwärts: **AUS**
- kurzer Piep: Schritt erledigt · hoher Doppelton: bereit für `F5`
- tiefer Brummton: Hinweis im Trainer-Fenster lesen

## Logdatei

Jeder Lauf schreibt `DeadIsland2Trainer.log` neben die `.exe` (mit allen Meldungen und einer Diagnose der
Unreal-Analyse: gefundene Strukturen, erkanntes Layout, Spielfigur, eingefrorene Werte). Findet der Trainer
bei einer Spielfigur kein Leben, schreibt er deren Zahlenwerte (Name = Wert) ins Log; erkennt er den Aufbau
der Spielstrukturen nicht, einen Rohdaten-Auszug. Wenn etwas nicht klappt: einfach Bescheid geben – die Datei
liegt im Projektordner und kann direkt ausgewertet werden.

## Gut zu wissen

- **Nur Solo bzw. als Host.** Der Trainer friert nur die lokale Spielfigur ein, nicht die von Koop-Gästen.
- Das Leben wird alle 2 ms zurückgesetzt. Ein einzelner Treffer, der mehr als dein *volles* Leben abzieht,
  könnte dich theoretisch trotzdem umhauen (sehr selten).
- Dead Island 2 hat kein Anti-Cheat; Denuvo wurde im Oktober 2025 entfernt.
- **Virenscanner** (z. B. G DATA) melden Trainer gern als „HackTool/Riskware“, weil sie in fremden
  Prozessspeicher schreiben. Dann eine Ausnahme für diesen Ordner anlegen.

## Wenn etwas nicht klappt

| Meldung / Problem | Lösung |
|---|---|
| „Kein Zugriff auf das Spiel (Fehler 5)“ | Trainer per Rechtsklick *als Administrator* starten |
| „Automatik nicht möglich“ | Manuelle Suche mit `F8` im Spiel; Logdatei schicken |
| „Spielfigur gefunden, aber kein Leben-Wert erkannt“ | Manuelle Suche mit `F8`; Logdatei schicken |
| „Nichts mehr übrig“ (manuell) | `F8` neu; `F2` sofort nach dem Treffer, `F4` nur bei ganz vollem Balken |
| Leben sinkt trotz „AN“ | `F5` aus, `F1`; sonst manuelle Suche – und Logdatei schicken |

## Projektstruktur

| Datei | Inhalt |
|---|---|
| `src/ue.*` | Unreal-Analyse: FNamePool (wächst mit), GUObjectArray, Layout-Erkennung, Spielfigur → Health |
| `src/scanner.*` | manuelle Wertesuche (Abbild, Filter, Beobachtung zwischen den Schritten) |
| `src/freezer.*` | Hintergrund-Thread zum Einfrieren, prüft vor jedem Schreiben, ob das Objekt noch lebt |
| `src/uobject.*` | PE-Parser, Erkennung von Unreal-Objekten (Profil) |
| `src/trainer_core.*` | gemeinsame Ablauflogik (Profil, Schnellsuche, Freeze-Einträge) |
| `src/main_win.cpp` | Konsolenoberfläche, Hotkeys, Automatik (erst im Spiel), Überwachung, Logdatei |
| `src/platform_win.cpp`, `src/win32.h`, `src/rt_win.cpp` | Windows-Schicht ohne SDK und C-Runtime |
| `tests/` | simuliertes UE4-Spiel (auch mit schrittweisem Start), Kerntests, End-to-End-Test der Oberfläche |

## Neu bauen und testen

In WSL oder Linux:

```bash
sudo apt install clang lld llvm
./build.sh              # erzeugt DeadIsland2Trainer.exe
./tests/run_tests.sh    # Kerntests + End-to-End-Test gegen ein simuliertes Spiel
```

## Änderungen in v2.2 (nach dem zweiten Test: Schaden nur „verlangsamt“)

Im echten Spiel liegt das Leben in `BPC_Player_SimpleHealth_C.Health` (Beispiel: 2424 von 2988). Eingefroren hat
das den Schaden nur gefühlt verlangsamt. Deshalb:

- **Versteckte Kopie lernen:** Muss der Trainer das Leben nach einem Treffer korrigieren, sucht er in der
  Health-Komponente, der Spielfigur und dem PlayerState nach einer zweiten Stelle mit genau demselben Wert.
  Hat sie beim nächsten Treffer wieder denselben Wert, wird sie mit eingefroren („Versteckte Kopie des Lebens
  gefunden“).
- **Unverwundbar-Schalter** der Engine (`bCanBeDamaged`) wird zusätzlich gesetzt.
- **Fehlgriff entfernt:** `HealthFractionOnRevive` und ähnliche Werte (Revive, Fraction, Restore …) werden
  nicht mehr eingefroren.
- **Mehr Kandidaten:** bis zu 4096 Objekte der Spielfigur (vorher 512), mit Klassen-Cache.
- **Messung im Log:** Korrekturen je Wert (wie oft, wie tief das Leben fiel), Schreibfehler (z. B. vom
  Virenscanner blockiert – dann auch eine Meldung im Fenster), das Datenmodell der Health-Komponente und ein
  Änderungs-Journal (welche Werte sinken bei Treffern).

## Änderungen in v2.1 (nach dem ersten Test mit dem echten Spiel)

- **Automatik:** v2.0 hat die Namen-Tabelle des Spiels nur einmal beim Anhängen gelesen. Weil der Trainer
  schon während des Spielstarts dabei war, fehlten die später angelegten Namen-Blöcke – die Eigenschaften
  der Klassen waren „namenlos“ („64 Felder, 61 ungültig“). Jetzt wird die Tabelle laufend nachgeladen; dazu
  erkennt der Trainer mehrere Unreal-Layouts selbst und schreibt bei Problemen Rohdaten ins Log.
- **Manuelle Suche:** `F4` hat mit dem Wert vom letzten Schritt verglichen – wuchs das Leben bei `F3` noch,
  flog das echte Leben bei `F4` raus. Jetzt: neu einlesen, „voll und stillstehend“ prüfen; `F2`/`F3`
  vergleichen mit dem größten/kleinsten Wert seit dem letzten Schritt.
- **Erst im Spiel:** Im Startbildschirm und Menü wird nicht mehr gesucht; `F1` startet keine manuelle Suche
  mehr von selbst.

Getestet gegen ein simuliertes UE-4.25-Spiel mit **schrittweisem Start wie beim echten Spiel** (Trainer hängt
sich früh an, Eigenschaftsnamen entstehen erst später in neuen Namen-Blöcken, Hauptmenü mit Kamera-Figur, dann
Spielstand), einer **versteckten Kopie des Lebens** (die sichtbare Eigenschaft wird jeden Tick aus einem
unbenannten Wert neu gesetzt) und dem Engine-Schalter `bCanBeDamaged`: 52 Kernprüfungen und 54 End-to-End-Prüfungen
der echten Oberfläche.
