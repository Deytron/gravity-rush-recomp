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

/** Imports the supported decrypted app data without a license or any decryption keys. */
final class DecryptedDump {
    static final String DIRECTORY = "decrypted-game";
    static final String PACKAGE_STAGE_PREFIX = "pkg-import-";
    static final String ELF = "eboot.bin.elf";
    private static final String ARCHIVE = "Gravite.psarc";
    private static final String ARGS = "args.txt";

    /** One supported decrypted dump (or imported package) version. */
    static final class Version {
        final String title;        /* PS Vita TITLE_ID, e.g. PCSA00011 */
        final String label;        /* user-facing name, e.g. "PCSF00024 01.00" */
        final String elfSha256;    /* expected eboot.bin.elf sha256 */
        final String archiveSha256, argsSha256;
        final long archiveSize, argsSize;

        Version(String title, String label, String elfSha256, String archiveSha256, long archiveSize,
                String argsSha256, long argsSize) {
            this.title = title;
            this.label = label;
            this.elfSha256 = elfSha256;
            this.archiveSha256 = archiveSha256;
            this.archiveSize = archiveSize;
            this.argsSha256 = argsSha256;
            this.argsSize = argsSize;
        }
    }

    /** Supported versions; US first. */
    private static final Version[] VERSIONS = {
        new Version("PCSA00011", "PCSA00011 01.01",
                "e73b0aaa69ac389c2c51811e2d447812b38bc36d3e406f388f6fcb636aada325",
                "0aa2d2cfa44853a10553b2bf47bd3e43f1685de480adf3fa4eb8299d9bda0bcf", 1478434880L,
                "339bfd40348ea38ec0c0d3450b6f37dbd260b2251c28024162485ea2677d1fa2", 12),
        new Version("PCSF00024", "PCSF00024 01.00",
                "e73b0aaa69ac389c2c51811e2d447812b38bc36d3e406f388f6fcb636aada325",
                "e65cb9bac917e6254fbff9a786664e4555c9f4b40049ee8c251c686a2acba498", 1478770752L,
                "4800356d1407e1f72f6a7cfafc133ffa8f2926664c7065576bb9f9e299227df1", 12),
    };

    /** Accepted eboot.bin.elf sha256 values (one per supported version). */
    static Set<String> elfSha256s() {
        Set<String> out = new HashSet<>();
        for (Version version : VERSIONS) out.add(version.elfSha256);
        return out;
    }

    static String supportedVersions() {
        StringBuilder out = new StringBuilder();
        for (Version v : VERSIONS) {
            if (out.length() > 0) out.append(", ");
            out.append(v.label);
        }
        return out.toString();
    }

    static boolean isInstalled(Path root) {
        Path dir = root.resolve(DIRECTORY);
        return Files.isRegularFile(dir.resolve(ELF)) && Files.isRegularFile(dir.resolve(ARCHIVE)) &&
                Files.isRegularFile(dir.resolve(ARGS));
    }

    static synchronized void install(InputStream input, Path root,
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
                long limit = name.equals(ARCHIVE) ? maxArchiveSize() : name.equals(ARGS) ? maxArgsSize() : 8L * 1024 * 1024;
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
                            int percent = (int) (size * 100 / maxArchiveSize());
                            if (percent != lastPercent) {
                                lastPercent = percent;
                                progress.accept("Copying Gravite.psarc… " + percent + "%");
                            }
                        }
                    }
                }
                if (name.equals(ELF)) {
                    if (!elfSha256s().contains(hex(digest.digest()))) {
                        throw new IOException("eboot.bin.elf does not match any supported decrypted Gravity Rush dump.");
                    }
                } else if (!matchesAnyVersion(name, hex(digest.digest()))) {
                    throw new IOException(name + " does not match any supported decrypted Gravity Rush dump.");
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
        Path app = publishedApp(staging);
        if (app == null) {
            throw new IOException("The imported package did not produce a supported Gravity Rush game folder.");
        }
        Path dest = root.resolve(DIRECTORY);
        if (isInstalled(root)) throw new IOException("Delete the current dump before importing another one.");
        Version version = versionFor(app);
        progress.accept("Verifying the extracted game…");
        verifyFile(app.resolve(ARCHIVE), version.archiveSize, version.archiveSha256, cancelled);
        verifyFile(app.resolve(ARGS), version.argsSize, version.argsSha256, cancelled);
        Files.move(staging.resolve(ELF), app.resolve(ELF));
        checkCancelled(cancelled);
        remove(dest);
        Files.move(app, dest, StandardCopyOption.ATOMIC_MOVE);
    }

    /** The ux0/app/<TITLE_ID> folder the importer created, or null when none matches a supported version. */
    private static Path publishedApp(Path staging) throws IOException {
        Path apps = staging.resolve("ux0/app");
        if (!Files.isDirectory(apps)) return null;
        for (Version version : VERSIONS) {
            Path app = apps.resolve(version.title);
            if (Files.isDirectory(app)) return app;
        }
        return null;
    }

    private static Version versionFor(Path app) throws IOException {
        for (Version version : VERSIONS) {
            if (app.getFileName().toString().equals(version.title)) return version;
        }
        throw new IOException("Unexpected game folder: " + app.getFileName());
    }

    private static long maxArchiveSize() {
        long max = 0;
        for (Version version : VERSIONS) max = Math.max(max, version.archiveSize);
        return max;
    }

    private static long maxArgsSize() {
        long max = 0;
        for (Version version : VERSIONS) max = Math.max(max, version.argsSize);
        return max;
    }

    /** True when (size, hash) matches any supported version's copy of the named file. */
    private static boolean matchesAnyVersion(String name, String hash) {
        for (Version version : VERSIONS) {
            if (name.equals(ARCHIVE) && version.archiveSha256.equals(hash)) return true;
            if (name.equals(ARGS) && version.argsSha256.equals(hash)) return true;
        }
        return false;
    }

    private static void verifyFile(Path path, long size, String hash, BooleanSupplier cancelled) throws IOException {
        if (Files.isRegularFile(path) && Files.size(path) == size) {
            MessageDigest digest = sha256();
            try (InputStream in = Files.newInputStream(path)) {
                byte[] buf = new byte[64 * 1024];
                for (int n; (n = in.read(buf)) != -1;) {
                    checkCancelled(cancelled);
                    digest.update(buf, 0, n);
                }
            }
            if (hash.equals(hex(digest.digest()))) return;
        }
        throw new IOException(path.getFileName() + " does not match any supported decrypted Gravity Rush dump.");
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
