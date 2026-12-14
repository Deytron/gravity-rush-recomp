package com.gravityport.app;

import java.util.Locale;

public final class VitaLanguageTest {
    public static void main(String[] args) {
        expect("pt-BR", 17);
        expect("pt-PT", 7);
        expect("es-MX", 3);
        expect("fr-CA", 2);
        expect("ja-JP", 0);
        expect("en-GB", 18);
        expect("en-US", 1);
        expect("zh-Hans-TW", 11);
        expect("zh-Hant-CN", 10);
        expect("zh-HK", 10);
        expect("zh-CN", 11);
        expect("nn-NO", 15);
        expect("ar-EG", 1);
        expect("und", 1);
        expect(null, 1);

        // US package (PCSA00011): EN, FR, ES, PT-BR; anything else falls back to US English.
        int[] us = GameLanguages.US_VITA_IDS;
        expectFor("de-DE", 1, us);      // German is not in the US set
        expectFor("pt-PT", 1, us);      // PT-PT is not in the US set
        expectFor("it-IT", 1, us);
        expectFor("fr-FR", 2, us);
        expectFor("es-ES", 3, us);
        expectFor("pt-BR", 17, us);
        expectFor("en-GB", 1, us);      // US has no GB variant
        expectFor("ja-JP", 1, us);

        // EU package (PCSF00024): DE, ES, FR, EN-GB, IT; fallback is German.
        int[] eu = GameLanguages.EU_VITA_IDS;
        expectFor("de-DE", 4, eu);
        expectFor("en-US", 4, eu);      // no sce_EN.gxt; falls back to the first EU language
        expectFor("en-GB", 18, eu);
        expectFor("fr-FR", 2, eu);
        expectFor("es-ES", 3, eu);
        expectFor("it-IT", 5, eu);
        expectFor("pt-BR", 4, eu);
        expectFor("ja-JP", 4, eu);

        // GameLanguages.forTitle maps the importer's title id.
        if (GameLanguages.forTitle("PCSF00024") != GameLanguages.EU_VITA_IDS) throw new AssertionError("EU title mapping");
        if (GameLanguages.forTitle("PCSA00011") != GameLanguages.US_VITA_IDS) throw new AssertionError("US title mapping");
        if (GameLanguages.forTitle(null) != GameLanguages.US_VITA_IDS) throw new AssertionError("unknown title mapping");
    }

    private static void expect(String tag, int expected) {
        int actual = VitaLanguage.fromLocale(tag == null ? null : Locale.forLanguageTag(tag));
        if (actual != expected) throw new AssertionError(tag + ": expected " + expected + ", got " + actual);
    }

    private static void expectFor(String tag, int expected, int[] vitaIds) {
        int actual = VitaLanguage.forLocale(Locale.forLanguageTag(tag), vitaIds);
        if (actual != expected) throw new AssertionError(tag + ": expected " + expected + ", got " + actual);
    }
}