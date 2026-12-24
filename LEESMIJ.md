# NPO Radio 2 Top 2000 voor VISE

Luister naar de Top 2000 terwijl je door het spel rijdt. Deze gratis plugin voor
[VISE](https://github.com/letilav0/VISE) zet "NPO Radio 2 Top 2000" als echte zender op het radiowiel, met de
live-uitzending van NPO Radio 2. De Top 2000 loopt van eerste kerstdag tot en met 31 december; de rest van
het jaar hoor je gewoon NPO Radio 2.

- Afstemmen gaat direct: de plugin maakt verbinding zodra het spel start.
- Bij elk nummer verschijnt een paneel met de hoes, de plek in de Top 2000, het verschil met vorig jaar, de
  hoogste plek ooit, een grafiek vanaf 1999 en het verhaal achter het nummer. Wat de site van NPO Radio 2
  niet heeft, blijft weg.

## Wat heb je nodig?

- Een Windows-pc waarop het spel (versie `1.0.2.1`) al met VISE werkt. Dit project bevat het spel niet en
  helpt je er ook niet aan.
- Internet: ongeveer 86 MB per uur.

## Installeren

1. Download de zip bij de [nieuwste release](https://github.com/tommy2d/vise-top2000/releases/latest).
2. Sluit het spel en pak de zip uit in de map waar de `.exe` staat waarmee je het spel met VISE start. De
   bestanden komen dan vanzelf in `plugins` en `scripts`.
3. Start het spel, stap in een auto en kies "NPO Radio 2 Top 2000" op het radiowiel.

Verwijderen: haal `vise-top2000.asi` en `vise-top2000.ini` uit `plugins`, en de map `scripts/top2000`.

## Werkt het niet?

- Gebruik je ook de plugin Custom Radio? Haal die dan weg, want de twee zitten elkaar in de weg.
- Loopt het spel vast? Zet `native = false` in `plugins/vise-top2000.ini`.
- Nog steeds mis? Maak een [issue](https://github.com/tommy2d/vise-top2000/issues) aan, met de regels uit
  `vise.log` waar `[top2000]` in staat.

In `vise-top2000.ini` kun je ook het volume aanpassen en het paneel verplaatsen, langer laten staan of uitzetten.

*Dit is een fanproject. Het is niet gemaakt of goedgekeurd door de NPO, NPO Radio 2 of de makers van het spel.*
