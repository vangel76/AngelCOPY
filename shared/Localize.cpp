#include "Localize.h"

namespace loc {

namespace {

// Index must match enum S exactly.
const wchar_t* kEn[] = {
    // menu
    L"Copy here FAST (AngelCOPY)",
    L"Move here FAST (AngelCOPY)",
    L"Delete FAST (AngelCOPY)",
    L"Copy here with the AngelCOPY engine",
    L"Move here with the AngelCOPY engine",
    L"Delete permanently (no Recycle Bin), asks first",
    // progress
    L"AngelCOPY \x2014 Copying",
    L"AngelCOPY \x2014 Moving",
    L"AngelCOPY \x2014 Deleting",
    L"Copying items\x2026",
    L"Moving items\x2026",
    L"Deleting permanently\x2026",
    L"%d%%   \x2022   %s   \x2022   %s/s average   \x2022   %llu %s   \x2022   %s",
    L"Done",
    L"Done \x2014 %llu %s skipped",
    L"Finished with errors",
    L"Cancelled",
    L"Cancelling\x2026",
    L"Close",
    L"Cancel",
    L"%llu %s \x2014 details below:",
    L"%llu %s skipped \x2014 details below:",
    L"Skipped %llu identical %s (%s) \x2014 already up to date at the destination, "
    L"nothing to copy.\r\n",
    L"Skipped %llu existing %s (%s) \x2014 %s.\r\n",
    L"they already existed (\"Skip existing\" was chosen)",
    L"the destination copy was newer (\"Only if newer\" was chosen)",
    L"robocopy reported a failure but printed no error lines (often: destination "
    L"disk full, or access denied).",
    L"Errors:\r\n",
    // conflict
    L"AngelCOPY \x2014 Files already exist",
    L"%llu file at the destination differs from the source.",
    L"%llu files at the destination differ from the source.",
    L"Choose what to do before copying:",
    L"Choose what to do before moving:",
    L"\x2026 and %llu more",
    L"Replace all",
    L"Only if newer",
    L"Skip existing",
    // delete
    L"AngelCOPY \x2014 Delete permanently?",
    L"Permanently delete %llu %s (%s) in %llu %s?",
    L"This does NOT use the Recycle Bin. The files cannot be restored.",
    L"Delete permanently",
    // chart layout
    L"%d%% complete",
    L"Speed: %s/s",
    L"Name: %s",
    L"Time remaining: About %s",
    L"Items remaining: %llu %s (%s)",
    L"calculating\x2026",
    // mirror
    L"Mirror here FAST (AngelCOPY)",
    L"Make this folder an exact copy of the source (AngelCOPY engine, deletes extras)",
    L"AngelCOPY \x2014 Mirroring",
    L"Mirroring items\x2026",
    L"AngelCOPY \x2014 Confirm mirror",
    L"%llu file will be copied or overwritten (%s).",
    L"%llu files will be copied or overwritten (%s).",
    L"%llu item at the destination will be permanently DELETED (%s):",
    L"%llu items at the destination will be permanently DELETED (%s):",
    L"Nothing at the destination needs deleting.",
    L"The destination becomes an exact copy of the source. This cannot be undone.",
    L"Mirror",
    // low disk space
    L"AngelCOPY \x2014 Not enough space?",
    L"This needs about %s, but the destination has only %s free.",
    L"Short by about %s.",
    L"The estimate ignores compression and deduplication, so it may still fit. "
    L"Proceeding risks a partial copy if it does not.",
    L"Try anyway",
    // preparing
    L"AngelCOPY \x2014 Preparing",
    L"Analyzing folders\x2026",
    L"%llu %s found so far",
    // agent
    L"AngelCOPY \x2014 Explorer shortcuts",
    L"Intercept Ctrl+V, Shift+Del and Alt+Enter in Explorer",
    L"Exit",
    // same-folder copy
    L"Copy",
    // completion balloon
    L"Done \x2014 %s in %s",
    // delete rate
    L"%llu items/s",
    L"%d%%   \x2022   %llu %s   \x2022   %llu items/s average   \x2022   %s",
    // keep-open checkbox
    L"Keep window open when done",
    // mirror completion summary
    L"%d%%   \x2022   %s   \x2022   %s/s average   \x2022   %llu %s   \x2022   %llu deleted   \x2022   %s",
    // volume queue
    L"Waiting for another AngelCOPY transfer on the same drive\x2026",
    L"Start anyway (run in parallel)",
    // Unreal preset
    L"AngelCOPY \x2014 Unreal project",
    L"Unreal project detected.",
    L"Skip regenerable cache folders (DerivedDataCache, Intermediate, Saved, Binaries)",
    L"These rebuild from the project and bloat the copy \x2014 skipping them is much faster.",
    L"Continue",
    // properties dialog
    L"Properties FAST (AngelCOPY)",
    L"Fast size and file count (AngelCOPY engine)",
    L"AngelCOPY \x2014 Properties",
    L"%llu items selected",
    L"Contents: %llu %s, %llu %s",
    L"Size: %s (%llu bytes)",
    L"Created: %s",
    L"Modified: %s",
    L"Attributes: %s",
    L"Windows properties\x2026",
    L"Directory", L"Read-only", L"Hidden", L"System", L"Archive",
    L"Compressed",
    // tray guide
    L"Open guide",
    // image compare dialog
    L"Compare images one by one\x2026",
    L"AngelCOPY \x2014 Compare images",
    L"Image %llu of %llu already exists at the destination",
    L"New (source)",
    L"Existing (destination)",
    L"Size: %s%s",
    L"Dimensions: %u \x00D7 %u%s",
    L"Dimensions: \x2014",
    L"Modified: %s%s",
    L"  (newer)",
    L"  (larger)",
    L"  (more pixels)",
    L"No preview",
    L"Click an image to keep that one. Right-click: open full size.",
    L"Do the same for the 1 remaining conflict",
    L"Do the same for all %llu remaining conflicts",
    L"Keep new",
    L"Keep existing",
    L"Keep both",
    L"as chosen in the conflict prompt",
    L"Keep this one",
    L"\x201CKeep both\x201D saves the new image as: %s",
    L"The destination is the source folder itself or lies inside it. Nothing was changed.",
    L"This mirror would delete its own source, because the source lies inside the destination folder. Nothing was changed.",
    L"Two of the selected items would be mirrored onto the same destination. Mirror them one at a time. Nothing was changed.",
    L"This would overwrite files of the source itself, because the source lies inside the destination folder. Rename the source folder first. Nothing was changed.",
    L"  \x2014  previous version kept, the mirror was not completed",
};

const wchar_t* kDe[] = {
    // menu
    L"Hierher kopieren FAST (AngelCOPY)",
    L"Hierher verschieben FAST (AngelCOPY)",
    L"Löschen FAST (AngelCOPY)",
    L"Hierher kopieren mit der AngelCOPY-Engine",
    L"Hierher verschieben mit der AngelCOPY-Engine",
    L"Endgültig löschen (kein Papierkorb), fragt vorher",
    // progress
    L"AngelCOPY \x2014 Kopieren",
    L"AngelCOPY \x2014 Verschieben",
    L"AngelCOPY \x2014 Löschen",
    L"Elemente werden kopiert\x2026",
    L"Elemente werden verschoben\x2026",
    L"Wird endgültig gelöscht\x2026",
    L"%d%%   \x2022   %s   \x2022   %s/s Durchschnitt   \x2022   %llu %s   \x2022   %s",
    L"Fertig",
    L"Fertig \x2014 %llu %s übersprungen",
    L"Mit Fehlern beendet",
    L"Abgebrochen",
    L"Wird abgebrochen\x2026",
    L"Schließen",
    L"Abbrechen",
    L"%llu %s \x2014 Details unten:",
    L"%llu %s übersprungen \x2014 Details unten:",
    L"%llu identische %s (%s) übersprungen \x2014 am Ziel bereits aktuell, "
    L"nichts zu kopieren.\r\n",
    L"%llu vorhandene %s (%s) übersprungen \x2014 %s.\r\n",
    L"sie waren bereits vorhanden (\"Vorhandene überspringen\" gewählt)",
    L"die Datei am Ziel war neuer (\"Nur wenn neuer\" gewählt)",
    L"robocopy meldet einen Fehler, hat aber keine Fehlerzeilen ausgegeben "
    L"(oft: Ziel-Datenträger voll oder Zugriff verweigert).",
    L"Fehler:\r\n",
    // conflict
    L"AngelCOPY \x2014 Dateien existieren bereits",
    L"%llu Datei am Ziel unterscheidet sich von der Quelle.",
    L"%llu Dateien am Ziel unterscheiden sich von der Quelle.",
    L"Vor dem Kopieren wählen:",
    L"Vor dem Verschieben wählen:",
    L"\x2026 und %llu weitere",
    L"Alle ersetzen",
    L"Nur wenn neuer",
    L"Vorhandene überspringen",
    // delete
    L"AngelCOPY \x2014 Endgültig löschen?",
    L"%llu %s (%s) in %llu %s endgültig löschen?",
    L"Kein Papierkorb. Die Dateien können nicht wiederhergestellt werden.",
    L"Endgültig löschen",
    // chart layout
    L"%d%% abgeschlossen",
    L"Geschwindigkeit: %s/s",
    L"Name: %s",
    L"Restdauer: Ungefähr %s",
    L"Verbleibende Elemente: %llu %s (%s)",
    L"wird berechnet\x2026",
    // mirror
    L"Hierher spiegeln FAST (AngelCOPY)",
    L"Ordner wird exakte Kopie der Quelle (AngelCOPY-Engine, löscht Überzähliges)",
    L"AngelCOPY \x2014 Spiegeln",
    L"Elemente werden gespiegelt\x2026",
    L"AngelCOPY \x2014 Spiegeln bestätigen",
    L"%llu Datei wird kopiert oder überschrieben (%s).",
    L"%llu Dateien werden kopiert oder überschrieben (%s).",
    L"%llu Element am Ziel wird endgültig GELÖSCHT (%s):",
    L"%llu Elemente am Ziel werden endgültig GELÖSCHT (%s):",
    L"Am Ziel muss nichts gelöscht werden.",
    L"Das Ziel wird eine exakte Kopie der Quelle. Das kann nicht rückgängig gemacht werden.",
    L"Spiegeln",
    // low disk space
    L"AngelCOPY \x2014 Zu wenig Speicher?",
    L"Es werden etwa %s benötigt, am Ziel sind aber nur %s frei.",
    L"Es fehlen etwa %s.",
    L"Die Schätzung berücksichtigt keine Komprimierung oder Deduplizierung, es "
    L"könnte also doch passen. Fortfahren riskiert eine unvollständige Kopie, "
    L"falls nicht.",
    L"Trotzdem versuchen",
    // preparing
    L"AngelCOPY \x2014 Vorbereiten",
    L"Ordner werden analysiert\x2026",
    L"Bisher %llu %s gefunden",
    // agent
    L"AngelCOPY \x2014 Explorer-Tastenkürzel",
    L"Strg+V, Umschalt+Entf und Alt+Eingabe im Explorer abfangen",
    L"Beenden",
    // same-folder copy
    L"Kopie",
    // completion balloon
    L"Fertig \x2014 %s in %s",
    // delete rate
    L"%llu Elem./s",
    L"%d%%   \x2022   %llu %s   \x2022   %llu Elem./s Durchschnitt   \x2022   %s",
    // keep-open checkbox
    L"Fenster nach Abschluss geöffnet lassen",
    // mirror completion summary
    L"%d%%   \x2022   %s   \x2022   %s/s Durchschnitt   \x2022   %llu %s   \x2022   %llu gelöscht   \x2022   %s",
    // volume queue
    L"Wartet auf anderen AngelCOPY-Vorgang auf demselben Laufwerk\x2026",
    L"Trotzdem starten (parallel)",
    // Unreal preset
    L"AngelCOPY \x2014 Unreal-Projekt",
    L"Unreal-Projekt erkannt.",
    L"Cache-Ordner überspringen (DerivedDataCache, Intermediate, Saved, Binaries)",
    L"Diese lassen sich aus dem Projekt neu erzeugen und blähen die Kopie stark auf \x2014 überspringen ist viel schneller.",
    L"Weiter",
    // properties dialog
    L"Eigenschaften FAST (AngelCOPY)",
    L"Größe und Dateianzahl schnell zählen (AngelCOPY-Engine)",
    L"AngelCOPY \x2014 Eigenschaften",
    L"%llu Elemente ausgewählt",
    L"Inhalt: %llu %s, %llu %s",
    L"Größe: %s (%llu Bytes)",
    L"Erstellt: %s",
    L"Geändert: %s",
    L"Attribute: %s",
    L"Windows-Eigenschaften\x2026",
    L"Verzeichnis", L"Schreibgeschützt", L"Versteckt", L"System", L"Archiv",
    L"Komprimiert",
    // tray guide
    L"Anleitung öffnen",
    // image compare dialog
    L"Bilder einzeln vergleichen\x2026",
    L"AngelCOPY \x2014 Bilder vergleichen",
    L"Bild %llu von %llu ist am Ziel bereits vorhanden",
    L"Neu (Quelle)",
    L"Vorhanden (Ziel)",
    L"Größe: %s%s",
    L"Abmessungen: %u \x00D7 %u%s",
    L"Abmessungen: \x2014",
    L"Geändert: %s%s",
    L"  (neuer)",
    L"  (größer)",
    L"  (mehr Pixel)",
    L"Keine Vorschau",
    L"Bild anklicken = dieses behalten. Rechtsklick = in voller Größe öffnen.",
    L"Dasselbe für den 1 verbleibenden Konflikt tun",
    L"Dasselbe für alle %llu verbleibenden Konflikte tun",
    L"Neues behalten",
    L"Vorhandenes behalten",
    L"Beide behalten",
    L"wie im Konfliktdialog gewählt",
    L"Dieses behalten",
    L"\x201E" L"Beide behalten\x201C speichert das neue Bild als: %s",
    L"Das Ziel ist der Quellordner selbst oder liegt darin. Es wurde nichts geändert.",
    L"Dieses Spiegeln würde die eigene Quelle löschen, denn sie liegt im Zielordner. Es wurde nichts geändert.",
    L"Zwei der ausgewählten Elemente würden auf dasselbe Ziel gespiegelt. Bitte einzeln spiegeln. Es wurde nichts geändert.",
    L"Dabei würden Dateien der Quelle selbst überschrieben, denn sie liegt im Zielordner. Bitte zuerst den Quellordner umbenennen. Es wurde nichts geändert.",
    L"  \x2014  bisherige Version behalten, das Spiegeln wurde nicht abgeschlossen",
};

static_assert(ARRAYSIZE(kEn) == (size_t)S::COUNT, "English table out of sync with enum S");
static_assert(ARRAYSIZE(kDe) == (size_t)S::COUNT, "German table out of sync with enum S");

bool UseGerman() {
    static int cached = -1;
    if (cached < 0)
        cached = (PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_GERMAN) ? 1 : 0;
    return cached == 1;
}

} // namespace

const wchar_t* T(S id) {
    size_t i = (size_t)id;
    if (i >= (size_t)S::COUNT) return L"";
    return UseGerman() ? kDe[i] : kEn[i];
}

const wchar_t* NounFile(unsigned long long n) {
    if (UseGerman()) return n == 1 ? L"Datei" : L"Dateien";
    return n == 1 ? L"file" : L"files";
}

const wchar_t* NounFoldersIn(unsigned long long n) {
    // German dative plural after "in": "in 1 Ordner", "in 2 Ordnern".
    if (UseGerman()) return n == 1 ? L"Ordner" : L"Ordnern";
    return n == 1 ? L"folder" : L"folders";
}

const wchar_t* NounFolders(unsigned long long n) {
    if (UseGerman()) return L"Ordner"; // nominative: same in both numbers
    return n == 1 ? L"folder" : L"folders";
}

const wchar_t* NounError(unsigned long long n) {
    if (UseGerman()) return L"Fehler"; // same in both numbers
    return n == 1 ? L"error" : L"errors";
}

} // namespace loc
