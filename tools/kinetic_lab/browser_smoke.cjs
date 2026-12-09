/* Optional browser qualification: npm install playwright, then run against the
 * local evaluator. No browser test dependency is required to use the product.
 * KINETIC_PLAYWRIGHT_MODULE and KINETIC_BROWSER_EXECUTABLE allow system installs.
 */
"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs/promises");
const path = require("node:path");
const { createHash } = require("node:crypto");
const { spawn } = require("node:child_process");
const playwright = require(process.env.KINETIC_PLAYWRIGHT_MODULE || "playwright");

async function exercise(url, output) {
  await fs.mkdir(output, { recursive: true });
  await fs.rm(path.join(output, "report.json"), { force: true });
  await fs.rm(path.join(output, "failure.json"), { force: true });
  const kind = process.env.KINETIC_BROWSER || "chromium";
  const launchOptions = { headless: true };
  if (process.env.KINETIC_BROWSER_EXECUTABLE) {
    launchOptions.executablePath = process.env.KINETIC_BROWSER_EXECUTABLE;
  }
  if (kind === "chromium") launchOptions.args = ["--no-sandbox", "--disable-dev-shm-usage"];
  let browser, page;
  const errors = [];
  try {
  browser = await playwright[kind].launch(launchOptions);
  page = await browser.newPage({ viewport: { width: 1920, height: 1080 }, reducedMotion: "reduce" });
  page.on("pageerror", (error) => errors.push(error.message));
  page.on("console", (message) => {
    if (message.type() === "error" && !message.text().includes("Failed to load resource")) errors.push(message.text());
  });
    await page.goto(url, { waitUntil: "networkidle" });
    await page.waitForFunction(() => document.querySelector("#notice").textContent.startsWith("Native replay ready"));
    assert.equal(await page.locator("#byteGrid .byte").count(), 44);
    assert.equal(await page.locator(".profile-button").count(), 5);
    assert.equal(await page.locator("#play").textContent(), "Play");
    assert.match(await page.locator("#sourceBadge").textContent(), /SYNTHETIC/);
    const native = await page.evaluate(async () => {
      const info = await (await fetch("/api/info")).json();
      const post = async (endpoint, data) => (await fetch(endpoint, {
        method: "POST", headers: { "Content-Type": "application/json", "X-Kinetic-Token": info.token },
        body: JSON.stringify(data),
      })).json();
      const generated = await post("/api/generate", { score: "showcase", duration_s: 18, intensity: 1, tempo_bpm: 108, seed: 17 });
      const run = await post("/api/replay", { trace: generated.trace, config: {}, network: {} });
      return { hex: run.frames.filter(frame => frame.t_us <= 4e6).at(-1).packet.hex,
        engine_sha256: run.engine_sha256, packet_sha256: run.packet_sha256 };
    });
    assert.equal(await page.locator("#hexValue").textContent(), native.hex);
    await page.screenshot({ path: path.join(output, "desktop.png"), fullPage: true });

    await page.locator("#play").click();
    await page.waitForTimeout(220);
    await page.locator("#play").click();
    assert.equal(await page.locator("#play").textContent(), "Play");
    await page.locator("#scrub").evaluate(element => {
      element.value = "9.4"; element.dispatchEvent(new Event("input", { bubbles: true }));
    });
    await page.waitForFunction(() => document.querySelector("#timeReadout").textContent.startsWith("9.40"));
    const atScrub = await page.locator("#hexValue").textContent();
    assert.equal(atScrub.length, 88);

    await page.locator('[data-profile="balanced"]').click();
    await page.waitForFunction(() => document.querySelector("#timelineCaption").textContent.startsWith("Balanced-v1"));
    assert.equal(await page.locator("#gain").isDisabled(), true);
    assert.match(await page.locator("#controlNote").textContent(), /inactive/);
    await page.locator('[data-profile="orientation"]').click();
    await page.waitForFunction(() => document.querySelector("#timelineCaption").textContent.startsWith("Orientation-v1"));
    assert.equal(await page.locator("#sensitivity").isDisabled(), true);
    assert.equal(await page.locator("#gain").isDisabled(), false);
    await page.locator('[data-profile="performance"]').click();
    await page.waitForFunction(() => document.querySelector("#timelineCaption").textContent.startsWith("KineticPerformance-v1"));
    await page.locator("#gain").evaluate(element => {
      element.value = "0"; element.dispatchEvent(new Event("input", { bubbles: true }));
    });
    await page.waitForFunction(() => document.querySelector("#packetRows").children[2].children[2].textContent === "0");
    assert.equal(await page.locator("#gainValue").textContent(), "0.00×");
    await page.locator("#gain").evaluate(element => {
      element.value = "1"; element.dispatchEvent(new Event("input", { bubbles: true }));
    });
    await page.waitForFunction(() => Number(document.querySelector("#packetRows").children[2].children[2].textContent) > 0);

    await page.locator("#compare").click();
    await page.waitForFunction(() => document.querySelector("#comparisonRows").children.length === 5);
    assert.equal(await page.locator("#comparisonPanel").isVisible(), true);
    await page.screenshot({ path: path.join(output, "comparison.png"), fullPage: true });

    const experimentDownload = page.waitForEvent("download");
    await page.locator("#exportExperiment").click();
    const experiment = await experimentDownload;
    const experimentPath = path.join(output, "saved-experiment.json");
    await experiment.saveAs(experimentPath);
    const saved = JSON.parse(await fs.readFile(experimentPath, "utf8"));
    assert.equal(saved.schema, "wledimuudp.kinetic-experiment.v1");
    assert.equal(saved.trace.source.kind, "synthetic");
    assert.equal(saved.evidence.packet_sha256.length, 64);

    const packetDownload = page.waitForEvent("download");
    await page.locator("#exportPackets").click();
    const packets = await packetDownload;
    const packetPath = path.join(output, "generated-packets.bin");
    await packets.saveAs(packetPath);
    const packetBytes = await fs.readFile(packetPath);
    assert.equal(packetBytes.length % 44, 0);
    assert.equal(createHash("sha256").update(packetBytes).digest("hex"), saved.evidence.packet_sha256);

    await page.locator('[data-profile="ambient"]').click();
    await page.waitForFunction(() => document.querySelector("#timelineCaption").textContent.startsWith("AmbientFlow-v1"));
    await page.locator("#traceFile").setInputFiles(experimentPath);
    await page.waitForFunction(() => document.querySelector("#timelineCaption").textContent.startsWith("KineticPerformance-v1"));
    assert.equal(await page.locator("#gainValue").textContent(), "1.00×");
    assert.ok((await page.locator("#provenance").textContent()).includes(saved.evidence.packet_sha256));

    await page.locator(".advanced > summary").click();
    const settingsDownload = page.waitForEvent("download");
    await page.locator("#exportFirmware").click();
    const settings = await settingsDownload;
    await settings.saveAs(path.join(output, "instrument.local.hpp"));
    const header = await fs.readFile(path.join(output, "instrument.local.hpp"), "utf8");
    assert.match(header, /namespace wledimuudp::instrument_settings/);
    assert.match(header, /kSpectralMotion/);
    assert.doesNotMatch(header, /kWifiSsid|kWifiPassword/);

    await page.locator("#outageEnabled").check();
    await page.waitForFunction(() => document.querySelector("#notice").textContent.startsWith("Native replay ready"));
    await page.locator("#scrub").evaluate(element => {
      element.value = "9"; element.dispatchEvent(new Event("input", { bubbles: true }));
    });
    await page.waitForFunction(() => document.querySelector("#transportTag").textContent.includes("SUPPRESSED"));

    await page.locator("#padPanel > summary").click();
    await page.locator("#record").click();
    const pad = await page.locator("#motionPad").boundingBox();
    await page.mouse.move(pad.x + pad.width * 0.65, pad.y + pad.height * 0.4);
    await page.mouse.click(pad.x + pad.width * 0.65, pad.y + pad.height * 0.4);
    await page.waitForTimeout(300);
    await page.keyboard.press("Space");
    await page.mouse.move(pad.x + pad.width * 0.3, pad.y + pad.height * 0.7, { steps: 12 });
    await page.waitForTimeout(350);
    await page.locator("#record").click();
    await page.waitForFunction(() => document.querySelector("#traceCaption").textContent.startsWith("Recorded gesture pad"));
    await page.waitForFunction(() => document.querySelector("#notice").textContent.startsWith("Native replay ready"));
    assert.match(await page.locator("#sourceBadge").textContent(), /SYNTHETIC/);

    await page.locator("#score").selectOption("recovery");
    await page.locator("#generate").click();
    await page.waitForFunction(() => document.querySelector("#traceCaption").textContent.startsWith("Interrupted gesture"));
    await page.waitForFunction(() => document.querySelector("#notice").textContent.startsWith("Native replay ready"));
    await page.locator("#scrub").evaluate(element => {
      element.value = "10.5"; element.dispatchEvent(new Event("input", { bubbles: true }));
    });
    await page.waitForFunction(() => document.querySelector("#transportTag").textContent === "NO CURRENT FRAME");
    assert.match(await page.locator("#peakTag").textContent(), /^LAST PEAK /);
    assert.equal((await page.locator("#hexValue").textContent()).length, 88);

    const headerRow = "timestamp_us,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps,valid\n";
    const csv = headerRow + Array.from({ length: 600 }, (_, i) => (i * 5000) + ",0,0,1,0,0,0,1").join("\n") + "\n";
    await page.locator("#traceFile").setInputFiles({ name: "unknown.csv", mimeType: "text/csv", buffer: Buffer.from(csv) });
    await page.waitForFunction(() => document.querySelector("#sourceBadge").textContent.includes("UNCLASSIFIED"));
    await page.waitForFunction(() => document.querySelector("#notice").textContent.startsWith("Native replay ready"));
    await page.locator("#traceFile").setInputFiles({ name: "invalid.csv", mimeType: "text/csv", buffer: Buffer.from(headerRow + "0,nan,0,1,0,0,0,1\n") });
    await page.waitForFunction(() => document.querySelector("#notice").classList.contains("error"));
    assert.equal(await page.locator("#exportExperiment").isDisabled(), true);

    await page.reload({ waitUntil: "networkidle" });
    await page.waitForFunction(() => document.querySelector("#notice").textContent.startsWith("Native replay ready"));
    await page.setViewportSize({ width: 390, height: 844 });
    await page.waitForTimeout(100);
    const overflow = await page.evaluate(() => document.documentElement.scrollWidth > innerWidth + 1);
    assert.equal(overflow, false, "mobile layout must not overflow horizontally");
    await page.screenshot({ path: path.join(output, "mobile.png"), fullPage: true });
    assert.deepEqual(errors, []);
    const report = { browser: kind, browser_version: browser.version(), platform: process.platform,
      engine_sha256: native.engine_sha256, initial_packet_sha256: native.packet_sha256,
      viewport: "1920x1080 and 390x844", status: "PASS", checks: [
      "44 exact bytes match independently requested native replay", "five profiles", "pause/scrub",
      "legacy/orientation inactive controls", "gain change reaches native packets", "five-way comparison",
      "experiment download and import", "packet export hash", "historical frame gap label",
      "credential-free firmware header", "offline eligibility", "synthetic gesture recording",
      "unknown CSV provenance", "invalid trace rejection", "responsive layout", "no JavaScript/CSP errors",
    ] };
    await fs.writeFile(path.join(output, "report.json"), JSON.stringify(report, null, 2) + "\n");
    console.log(JSON.stringify(report));
  } catch (error) {
    let readouts = null;
    if (page && !page.isClosed()) {
      readouts = await page.evaluate(() => Object.fromEntries(
        ["notice", "traceCaption", "timelineCaption", "transportTag", "timeReadout"].map(id => [
          id, document.getElementById(id)?.textContent || "",
        ]),
      )).catch(() => null);
      await page.screenshot({ path: path.join(output, "failure.png"), fullPage: true, timeout: 5000 }).catch(() => {});
    }
    await fs.writeFile(path.join(output, "failure.json"), JSON.stringify({
      status: "FAIL", browser: kind, platform: process.platform,
      error: error.stack || String(error), console_errors: errors, readouts,
    }, null, 2) + "\n");
    throw error;
  } finally { if (browser) await browser.close(); }
}

async function main() {
  const target = process.argv[2] || "--spawn";
  const output = path.resolve(process.argv[3] || "dist/evidence/kinetic-browser");
  if (target !== "--spawn") return exercise(target, output);
  const args = [path.join(__dirname, "server.py"), "--port", "0"];
  if (process.env.KINETIC_PROBE) args.push("--engine", process.env.KINETIC_PROBE);
  const child = spawn(process.env.KINETIC_PYTHON || "python", args, {
    stdio: ["ignore", "pipe", "pipe"],
  });
  let diagnostic = "";
  child.stderr.on("data", chunk => { diagnostic = (diagnostic + chunk).slice(-4096); });
  try {
    const url = await new Promise((resolve, reject) => {
      let ready = "";
      const timeout = setTimeout(() => reject(new Error("Evaluator startup timed out: " + diagnostic)), 15000);
      const fail = error => { clearTimeout(timeout); reject(error); };
      child.once("error", fail);
      child.once("exit", code => fail(new Error("Evaluator exited " + code + ": " + diagnostic)));
      child.stdout.on("data", chunk => {
        ready = (ready + chunk).slice(-4096);
        const match = ready.match(/Kinetic Lab: (http:\/\/127\.0\.0\.1:\d+\/)/);
        if (match) { clearTimeout(timeout); resolve(match[1]); }
      });
    });
    await exercise(url, output);
  } finally { child.kill("SIGTERM"); }
}

main().catch(error => { console.error(error.stack || String(error)); process.exitCode = 1; });
