package com.gravityport.app;

/** The game languages each supported package ships, keyed by the importer's title id.
 *  The sets come from the extracted packages' per-language text files (Gravite.psarc gcd/sce_*.gxt,
 *  mirrored by the sce_sys/manual/<lang> folders); the two packages share the identical ELF, so
 *  the title id from the import marker decides which languages exist. Vita ids are SceSystemParamLang
 *  values (see VitaLanguage); -1 is the launcher's Device language, not a Vita id. */
final class GameLanguages {
    /** Device language: follows Android's locale through VitaLanguage.supported. */
    static final int DEVICE = -1;

    /** US package PCSA00011 01.01: gcd/sce_EN, sce_FR, sce_ES, sce_BR + manuals 01/02/03/17. */
    static final int[] US_VITA_IDS = {1, 2, 3, 17};
    /** EU package PCSF00024 01.00: gcd/sce_DE, sce_ES, sce_FR, sce_GB, sce_IT + manuals 02/03/04/05/18.
     *  Its English text is the GB variant; the package has no sce_EN.gxt. */
    static final int[] EU_VITA_IDS = {4, 3, 2, 18, 5};

    private GameLanguages() { }

    /** The Vita language ids the installed game ships for title (US default when unknown). */
    static int[] forTitle(String title) {
        return "PCSF00024".equals(title) ? EU_VITA_IDS : US_VITA_IDS;
    }

    static boolean supports(int[] vitaIds, int vitaId) {
        for (int id : vitaIds) if (id == vitaId) return true;
        return false;
    }

    /** First supported language when the saved pref doesn't match the current title. */
    static int fallback(int[] vitaIds) {
        return vitaIds.length > 0 ? vitaIds[0] : 1;
    }
}