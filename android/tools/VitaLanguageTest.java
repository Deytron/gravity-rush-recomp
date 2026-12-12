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
    }

    private static void expect(String tag, int expected) {
        int actual = VitaLanguage.fromLocale(tag == null ? null : Locale.forLanguageTag(tag));
        if (actual != expected) throw new AssertionError(tag + ": expected " + expected + ", got " + actual);
    }
}
