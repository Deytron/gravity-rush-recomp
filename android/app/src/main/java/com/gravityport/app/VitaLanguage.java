package com.gravityport.app;

import java.util.Locale;

final class VitaLanguage {
    private static final int ENGLISH_US = 1;

    private VitaLanguage() { }

    // SceSystemParamLang values, not game-specific language indexes.
    static int fromLocale(Locale locale) {
        if (locale == null) return ENGLISH_US;
        String country = locale.getCountry();
        return switch (locale.getLanguage()) {
            case "ja" -> 0;
            case "en" -> country.equals("GB") ? 18 : ENGLISH_US;
            case "fr" -> 2;
            case "es" -> 3;
            case "de" -> 4;
            case "it" -> 5;
            case "nl" -> 6;
            case "pt" -> country.equals("BR") ? 17 : 7;
            case "ru" -> 8;
            case "ko" -> 9;
            case "zh" -> switch (locale.getScript()) {
                case "Hant" -> 10;
                case "Hans" -> 11;
                default -> country.equals("TW") || country.equals("HK") || country.equals("MO") ? 10 : 11;
            };
            case "fi" -> 12;
            case "sv" -> 13;
            case "da" -> 14;
            case "no", "nb", "nn" -> 15;
            case "pl" -> 16;
            case "tr" -> 19;
            default -> ENGLISH_US;
        };
    }
}
