package com.gravityport.app;

import java.io.BufferedInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Comparator;
import java.util.HashSet;
import java.util.Set;
import java.util.concurrent.CancellationException;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/** Imports the supported decrypted app data without a license or any decryption keys.
 *  PCSA00011 (US, 01.01) and PCSF00024 (EU, 01.00) share the same eboot ELF; the archive and
 *  args.txt fingerprints select the title. */
final class DecryptedDump {
    static final String DIRECTORY = "decrypted-game";
    static final String PACKAGE_STAGE_PREFIX = "pkg-import-";
    static final String ELF = "eboot.bin.elf";
    private static final String ARCHIVE = "Gravite.psarc";
    private static final String ARCHIVE_SHA256 = "0aa2d2cfa44853a10553b2bf47bd3e43f1685de480adf3fa4eb8299d9bda0bcf";
    private static final long ARCHIVE_SIZE = 1478434880L;
    private static final String EU_ARCHIVE_SHA256 = "e65cb9bac917e6254fbff9a786664e4555c9f4b40049ee8c251c686a2acba498";
    private static final long EU_ARCHIVE_SIZE = 1478770752L;
    private static final String ARGS = "args.txt";
    private static final String ARGS_SHA256 = "339bfd40348ea38ec0c0d3450b6f37dbd260b2251c28024162485ea2677d1fa2";
    private static final long ARGS_SIZE = 12;
    private static final String EU_ARGS_SHA256 = "4800356d1407e1f72f6a7cfafc133ffa8f2926664c7065576bb9f9e299227df1";

    static boolean isInstalled(Path root) {
        Path dir = root.resolve(DIRECTORY);
        return Files.isRegularFile(dir.resolve(ELF)) && Files.isRegularFile(dir.resolve(ARCHIVE)) &&
                Files.isRegularFile(dir.resolve(ARGS));
    }

    static synchronized void install(InputStream input, Path root, String elfSha256,
                                     BooleanSupplier cancelled, Consumer<String> progress) throws IOException {
        Path dest = root.resolve(DIRECTORY);
        if (isInstalled(root)) throw new IOException("Delete the current dump before importing another one.");
        Path staging = Files.createTempDirectory(root, "dump-import-");
        try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(input))) {
            byte[] buffer = new byte[64 * 1024];
            Set<String> seen = new HashSet<>();
            for (ZipEntry entry; (entry = zip.getNextEntry()) != null; ) {
                checkCancelled(cancelled);
                String name = entry.getName();
                if (!seen.add(name)) throw new IOException("Duplicate ZIP entry: " + name);
                if (entry.isDirectory() && name.equals("sysdata/")) {
                    if (zip.read() != -1) throw new IOException("The sysdata directory entry must be empty.");
                    continue;
                }
                if (entry.isDirectory() || !(name.equals(ELF) || name.equals(ARCHIVE) || name.equals(ARGS) ||
                        name.matches("sysdata/(icon|icon_autosave|icon_empty|screenshot_overlay)\\.png"))) {
                    throw new IOException("Unexpected ZIP entry. Put eboot.bin.elf, Gravite.psarc, and args.txt at the ZIP root.");
                }
                long limit = name.equals(ARCHIVE) ? Math.max(ARCHIVE_SIZE, EU_ARCHIVE_SIZE) :
                        name.equals(ARGS) ? ARGS_SIZE : 8L * 1024 * 1024;
                if (entry.getSize() > limit) throw new IOException(name + " is too large.");
                Path target = staging.resolve(name);
                Files.createDirectories(target.getParent());
                MessageDigest digest = sha256();
                long size = 0;
                int lastPercent = -1;
                try (OutputStream out = Files.newOutputStream(target, StandardOpenOption.CREATE_NEW)) {
                    for (int n; (n = zip.read(buffer)) != -1; ) {
                        checkCancelled(cancelled);
                        size += n;
                        if (size > limit) throw new IOException(name + " is too large.");
                        digest.update(buffer, 0, n);
                        out.write(buffer, 0, n);
                        if (name.equals(ARCHIVE)) {
                            int percent = (int) (size * 100 / Math.max(ARCHIVE_SIZE, EU_ARCHIVE_SIZE));
                            if (percent != lastPercent) {
                                lastPercent = percent;
                                progress.accept("Copying Gravite.psarc… " + percent + "%");
                            }
                        }
                    }
                }
                String got = hex(digest.digest());
                boolean ok;
                if (name.equals(ELF)) {
                    ok = elfSha256.equals(got);
                } else if (name.equals(ARCHIVE)) {
                    ok = ARCHIVE_SHA256.equals(got) || EU_ARCHIVE_SHA256.equals(got);
                } else if (name.equals(ARGS)) {
                    ok = ARGS_SHA256.equals(got) || EU_ARGS_SHA256.equals(got);
                } else {
                    ok = true;
                }
                if (!ok) {
                    throw new IOException(name + " does not match the supported decrypted PCSA00011 (01.01) or PCSF00024 (01.00) dump.");
                }
            }
            if (!seen.contains(ELF) || !seen.contains(ARCHIVE) || !seen.contains(ARGS)) {
                throw new IOException("The ZIP must contain eboot.bin.elf, Gravite.psarc, and the original args.txt at its root.");
            }
            checkCancelled(cancelled);
            // An older bootstrap may have installed the dump without its startup arguments.
            remove(dest);
            Files.move(staging, dest, StandardCopyOption.ATOMIC_MOVE);
        } finally {
            remove(staging);
        }
    }

    // Called by the package worker while it owns the process-wide package import slot.
    static void reclaimPackageStages(Path root) throws IOException {
        try (java.nio.file.DirectoryStream<Path> stages = Files.newDirectoryStream(root, PACKAGE_STAGE_PREFIX + "*")) {
            for (Path stage : stages) {
                if (Files.isDirectory(stage, java.nio.file.LinkOption.NOFOLLOW_LINKS)) remove(stage);
            }
        }
    }

    static synchronized void publishPackage(Path root, Path staging, BooleanSupplier cancelled,
                                            Consumer<String> progress) throws IOException {
        Path appDir = staging.resolve("ux0/app");
        Path marker = staging.resolve("import_complete.txt");
        String title = markerTitle(marker);
        Path app;
        if (title != null) {
            app = appDir.resolve(title);
        } else {
            try (java.nio.file.DirectoryStream<Path> kids = Files.newDirectoryStream(appDir)) {
                app = null;
                for (Path kid : kids) {
                    if (app != null) throw new IOException("The staged import has more than one game folder.");
                    app = kid;
                }
            }
            if (app == null) throw new IOException("The staged import has no game folder.");
        }
        Path dest = root.resolve(DIRECTORY);
        if (isInstalled(root)) throw new IOException("Delete the current dump before importing another one.");
        progress.accept("Verifying the extracted game…");
        verifyFile(app.resolve(ARCHIVE), cancelled);
        verifyFile(app.resolve(ARGS), cancelled);
        Files.move(staging.resolve(ELF), app.resolve(ELF));
        checkCancelled(cancelled);
        remove(dest);
        Files.move(app, dest, StandardCopyOption.ATOMIC_MOVE);
    }

    static String markerTitle(Path marker) throws IOException {
        if (!Files.isRegularFile(marker)) return null;
        try (java.io.BufferedReader in = Files.newBufferedReader(marker)) {
            String line;
            while ((line = in.readLine()) != null) {
                if (line.startsWith("title=")) return line.substring(6).trim();
            }
        }
        return null;
    }

    /** The installed package's title id from the importer's marker at the files root
     *  (null when no marker exists). */
    static String installedTitle(Path root) {
        if (root == null) return null;
        try {
            return markerTitle(root.resolve("import_complete.txt"));
        } catch (IOException e) {
            return null;
        }
    }

    private static void verifyFile(Path path, BooleanSupplier cancelled) throws IOException {
        boolean archive = ARCHIVE.equals(path.getFileName().toString());
        String want = archive ? ARCHIVE_SHA256 : ARGS_SHA256;
        String wantEu = archive ? EU_ARCHIVE_SHA256 : EU_ARGS_SHA256;
        if (Files.isRegularFile(path)) {
            long size = Files.size(path);
            if ((archive && size != ARCHIVE_SIZE && size != EU_ARCHIVE_SIZE) ||
                    (!archive && size != ARGS_SIZE)) {
                throw new IOException(path.getFileName() + " does not match the supported decrypted PCSA00011 (01.01) or PCSF00024 (01.00) dump.");
            }
            MessageDigest digest = sha256();
            try (InputStream in = Files.newInputStream(path)) {
                byte[] buf = new byte[64 * 1024];
                for (int n; (n = in.read(buf)) != -1;) {
                    checkCancelled(cancelled);
                    digest.update(buf, 0, n);
                }
            }
            String got = hex(digest.digest());
            if (want.equals(got) || wantEu.equals(got)) return;
        }
        throw new IOException(path.getFileName() + " does not match the supported decrypted PCSA00011 (01.01) or PCSF00024 (01.00) dump.");
    }

    private static void checkCancelled(BooleanSupplier cancelled) {
        if (cancelled.getAsBoolean()) throw new CancellationException();
    }

    private static MessageDigest sha256() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new AssertionError(e);
        }
    }

    private static String hex(byte[] bytes) {
        StringBuilder out = new StringBuilder(bytes.length * 2);
        for (byte b : bytes) out.append(Character.forDigit(b >>> 4 & 15, 16)).append(Character.forDigit(b & 15, 16));
        return out.toString();
    }

    static void remove(Path root) throws IOException {
        if (!Files.exists(root)) return;
        try (Stream<Path> paths = Files.walk(root)) {
            for (Path path : (Iterable<Path>) paths.sorted(Comparator.reverseOrder())::iterator) Files.delete(path);
        }
    }
}
