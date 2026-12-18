// Build, sign (Minisign + ML-DSA-65), verify with argus.exe, and publish a
// GitHub Release on ALiingg/Argus with latest.json / beta.json manifests.
//
// Usage:
//   node scripts/publish-fork-release.mjs [--skip-build] [--installer <path>]
//       [--version <semver>] [--notes <markdown>] [--key-dir <dir>]
//       [--prerelease] [--dry-run]
//
// Keys are loaded from env vars (ARGUS_SIGNING_PRIVATE_KEY / ARGUS_PQ_SIGNING_KEY)
// or from <key-dir>/{minisign.key,pq.key} (default: ~/.argus-release-keys).
// Private keys are never written inside the repository.

import { execFileSync } from "node:child_process";
import {
  copyFileSync,
  existsSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  rmSync,
  statSync,
  writeFileSync,
} from "node:fs";
import { homedir, tmpdir } from "node:os";
import { basename, dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const root = join(dirname(fileURLToPath(import.meta.url)), "..");
const REPO_SLUG = "ALiingg/Argus";
const REPO_URL = "https://github.com/" + REPO_SLUG;

const args = process.argv.slice(2);
const hasFlag = (name) => args.includes(name);
const option = (name, fallback = null) => {
  const i = args.indexOf(name);
  return i >= 0 && i + 1 < args.length ? args[i + 1] : fallback;
};

const appConfig = JSON.parse(readFileSync(join(root, "resources/app.json"), "utf8"));
const version = option("--version", appConfig.version);
const keyDir = resolve(option("--key-dir", join(homedir(), ".argus-release-keys")));
const dryRun = hasFlag("--dry-run");
const skipBuild = hasFlag("--skip-build");
const prerelease = hasFlag("--prerelease") || version.includes("-");
const customNotes = option("--notes", null);

function run(cmd, cmdArgs, extraEnv = {}) {
  return execFileSync(cmd, cmdArgs, {
    cwd: root,
    stdio: "inherit",
    env: { ...process.env, ...extraEnv },
  });
}

function readSecret(envName, fileName, required) {
  const fromEnv = process.env[envName]?.trim();
  if (fromEnv) return fromEnv;
  const file = join(keyDir, fileName);
  if (existsSync(file)) return readFileSync(file, "utf8").trim();
  if (required) {
    throw new Error("Missing signing key: set " + envName + " or create " + file);
  }
  return "";
}

function findNewestInstaller() {
  const dir = join(root, "target/release/bundle/nsis");
  if (!existsSync(dir)) {
    throw new Error("Installer output directory missing: " + dir);
  }
  const files = readdirSync(dir)
    .filter((f) => f.endsWith("_x64-setup.exe"))
    .map((f) => ({ path: join(dir, f), mtime: statSync(join(dir, f)).mtimeMs }))
    .sort((a, b) => b.mtime - a.mtime);
  if (files.length === 0) {
    throw new Error("No *_x64-setup.exe found in " + dir);
  }
  return files[0].path;
}

if (!skipBuild) {
  console.log("[1/5] Building Release NSIS installer...");
  run("node", ["scripts/build.mjs", "--installer"]);
}

const sourceInstaller = resolve(option("--installer", findNewestInstaller()));
const signerExe = join(root, "target/debug/argus-update-signer.exe");
if (!existsSync(signerExe)) {
  console.log("[2/5] Building argus-update-signer...");
  run("cargo", ["build", "--locked", "-p", "argus-update-signer"]);
}

const minisignKey = readSecret("ARGUS_SIGNING_PRIVATE_KEY", "minisign.key", true);
const pqKey = readSecret("ARGUS_PQ_SIGNING_KEY", "pq.key", false);

const stage = mkdtempSync(join(tmpdir(), "argus-fork-release-"));
try {
  const installerName = "Argus_" + version + "_x64-setup.exe";
  const stagedInstaller = join(stage, installerName);
  copyFileSync(sourceInstaller, stagedInstaller);

  const today = new Date().toISOString().slice(0, 10);
  const notesBody =
    customNotes ??
    [
      "### ALiingg/Argus v" + version,
      "",
      "- Rebased onto upstream Argus v" + version + " (AGPL-3.0-or-later).",
      "- Includes AMD dual-CCD / arbitrary CPU Set scheduling & persistent rules.",
      "- Includes native screenshot, annotation, pin, magnifier, and offline OCR suite.",
      "- Includes wireless peripheral battery monitoring (Wireless-Device-Battery-Monitor drivers, GPL-3.0), taskbar vector icons, and green charging bolt indicator.",
      "- Self-hosted auto-update signed and served from " + REPO_URL + ".",
    ].join("\n");

  const notesPayload = JSON.stringify({
    version,
    releases: [{ version, date: today, notes: notesBody }],
  });
  const stagedNotes = join(stage, "release-notes.json");
  writeFileSync(stagedNotes, notesPayload, "utf8");

  console.log("[3/5] Signing " + installerName + " and release-notes.json...");
  const signEnv = {
    ARGUS_SIGNING_PRIVATE_KEY: minisignKey,
    ...(pqKey ? { ARGUS_PQ_SIGNING_KEY: pqKey } : {}),
  };
  run(signerExe, [version, stagedInstaller, stagedNotes], signEnv);

  const installerSig = readFileSync(stagedInstaller + ".sig", "utf8").trim();
  const installerPqSig = existsSync(stagedInstaller + ".pqsig")
    ? readFileSync(stagedInstaller + ".pqsig", "utf8").trim()
    : null;
  const notesSig = readFileSync(stagedNotes + ".sig", "utf8").trim();
  const notesPqSig = existsSync(stagedNotes + ".pqsig")
    ? readFileSync(stagedNotes + ".pqsig", "utf8").trim()
    : null;

  const x64Asset = {
    signature: installerSig,
    ...(installerPqSig ? { pqSignature: installerPqSig } : {}),
    url: REPO_URL + "/releases/download/v" + version + "/" + encodeURIComponent(installerName),
  };
  const manifest = {
    version,
    pub_date: new Date().toISOString(),
    platforms: {
      "windows-x86_64-nsis": x64Asset,
      "windows-x86_64": x64Asset,
    },
    argus: {
      releaseNotes: notesPayload,
      signature: notesSig,
      ...(notesPqSig ? { pqSignature: notesPqSig } : {}),
    },
  };
  const manifestText = JSON.stringify(manifest, null, 2) + "\n";
  const latestJson = join(stage, "latest.json");
  const betaJson = join(stage, "beta.json");
  writeFileSync(latestJson, manifestText, "utf8");
  writeFileSync(betaJson, manifestText, "utf8");

  const argusExe = join(root, "target/release/argus.exe");
  if (existsSync(argusExe)) {
    console.log("[4/5] Verifying signed manifest with target/release/argus.exe --argus-verify-update...");
    run(argusExe, ["--argus-verify-update", latestJson, stage]);
  } else {
    console.warn("[4/5] Skipped --argus-verify-update (target/release/argus.exe not found).");
  }

  const tag = "v" + version;
  const assets = [stagedInstaller, latestJson, betaJson];
  if (dryRun) {
    console.log("[5/5] Dry run complete. Would publish " + tag + " to " + REPO_SLUG + " with:");
    for (const f of assets) console.log("  - " + basename(f));
    console.log(manifestText);
  } else {
    console.log("[5/5] Publishing GitHub Release " + tag + " on " + REPO_SLUG + "...");
    let exists = false;
    try {
      execFileSync("gh", ["release", "view", tag, "-R", REPO_SLUG], { stdio: "ignore" });
      exists = true;
    } catch {
      exists = false;
    }
    if (exists) {
      run("gh", ["release", "upload", tag, ...assets, "-R", REPO_SLUG, "--clobber"]);
    } else {
      const createArgs = [
        "release",
        "create",
        tag,
        ...assets,
        "-R",
        REPO_SLUG,
        "--title",
        "Argus " + tag + " (ALiingg Fork)",
        "--notes",
        notesBody,
      ];
      if (prerelease) createArgs.push("--prerelease");
      run("gh", createArgs);
    }
    console.log("Published: " + REPO_URL + "/releases/tag/" + tag);
  }
} finally {
  rmSync(stage, { recursive: true, force: true });
}
