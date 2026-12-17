# MilkMate-Firmware

Die Firmware steuert die Milchdosierung auf dem Nucleo-F446RE mit Mbed OS. Das Hauptprogramm verbindet die Bedienung am Riverdi-Touchdisplay mit der Dosiersteuerung. Am Display kann eine vorgegebene Menge dosiert oder die Pumpe manuell betrieben werden.

- @ref Dosierung steuert die Pumpe und ermittelt die abgegebene Menge anhand des gemessenen oder geschätzten Durchflusses.
- @ref Pump steuert den Pumpenmotor und erfasst das Fehlersignal des Motortreibers.
- @ref FlowMeter liest den Durchflusssensor über I²C aus und stellt Messwerte und den Blasenerkennungswert bereit.
- @ref RiverdiRVT43 zeichnet die Bedienoberfläche und verarbeitet die Touch-Eingaben.
- @ref MilkMatePinMap.h definiert die Pinbelegung für das MilkMate-Board.
