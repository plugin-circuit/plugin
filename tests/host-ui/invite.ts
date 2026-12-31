// Host UI in the closed beta: the invite field where the picker would be and in the settings, "closed" isn't "offline",
// and the picker loads with the token the core got for it.
//
// Run: bun tests/host-ui/invite.ts [folder for screenshots]   (uses Playwright from ../website/node_modules)
import { join } from "node:path"
import { defaultSchema, defaultStores, installMockHost, serveHostUi } from "./mock_host"

const playwright = await import(join(import.meta.dir, "../../../website/node_modules/@playwright/test/index.mjs"))
const host = serveHostUi(join(import.meta.dir, "../../host-ui"))
const browser = await playwright.chromium.launch()
const page = await browser.newPage({ viewport: { width: 1000, height: 680 } })
const shot = async (name: string) => {
  if (!process.argv[2]) return
  await page.waitForTimeout(400) // transitions
  await page.screenshot({ path: join(process.argv[2], `${name}.png`) })
}

let failures = 0
const check = (ok: boolean, what: string, got?: unknown) => {
  console.log(`${ok ? "ok  " : "FAIL"} ${what}${ok ? "" : `  (got ${JSON.stringify(got)})`}`)
  if (!ok) failures++
}
const visible = (selector: string) => page.locator(selector).isVisible()
const app = (change: object) => page.evaluate((c: object) => { const w = window as any; w.__patch("app", { ...w.__stores.app, ...c }) }, change)
const asked = (name: string) => page.evaluate((n: string) => (window as any).__requests.filter((r: any) => r.name === n).map((r: any) => r.args), name)

const stores: any = defaultStores("http://127.0.0.1:9")
stores.app.access = "needed"
stores.plugin.installed = [{ id: "a.b", name: "Tapa", vendor: "Charlie Culbert", type: "audio-effect", sha256: "1" }]
await page.addInitScript(installMockHost, { stores, schema: defaultSchema })
await page.goto(`http://127.0.0.1:${host.port}/`)
await page.waitForTimeout(300)

check((await visible("#closed")) && !(await visible("#offline")) && !(await visible("#picker")), "without an invite: the field, not the picker or offline")
check((await asked("app.pickerToken")).length === 0, "no picker token is asked for")
check(await visible("#closed .installed button"), "downloaded plugins are offered")
await shot("invite-needed")

await page.fill("#closed input", "PC-AAAAA-BBBBB-CCCCC-DDDDD-EEEEE")
await page.keyboard.press("Enter")
await page.waitForTimeout(50)
check((await asked("app.setInvite"))[0]?.invite === "PC-AAAAA-BBBBB-CCCCC-DDDDD-EEEEE", "Enter sends it to the core", await asked("app.setInvite"))
await app({ access: "rejected", hasInvite: true })
check((await page.textContent("#closedTitle")) === "Your invite isn't valid", "a wrong one", await page.textContent("#closedTitle"))
check((await page.inputValue("#closed input")) === "PC-AAAAA-BBBBB-CCCCC-DDDDD-EEEEE", "what was typed stays, to correct it", await page.inputValue("#closed input"))
await shot("invite-rejected")
await app({ access: "limited", hasInvite: true })
check((await page.inputValue("#closed input")) !== "", "also while the store takes no more tries")
await shot("invite-limited")
await app({ access: "needed", online: false })
check((await visible("#offline")) && !(await visible("#closed")), "offline counts more than closed")

// the picker: the token in its address, a new one for each load
await page.evaluate(() => { (window as any).__picker = { token: "pcp_1" } })
await app({ access: "valid", user: "lena", hasInvite: true })
await page.waitForTimeout(50)
check((await page.inputValue("#closed input")) === "", "gone once the store has taken it")
const src = () => page.getAttribute("#picker", "src")
check((await src())!.includes("/select?") && (await src())!.endsWith("&access=pcp_1"), "valid: the picker loads with its token", await src())
await app({ access: "valid", user: "lena", hasInvite: true, error: "x" })
await page.waitForTimeout(50)
check((await asked("app.pickerToken")).length === 1, "it isn't loaded again for nothing", await asked("app.pickerToken"))
await page.evaluate(() => { (window as any).__picker = { token: "pcp_2" }; (0, eval)("ensurePicker(true)") })
await page.waitForTimeout(50)
check((await src())!.endsWith("&access=pcp_2"), "loaded again: a new token", await src())
await page.evaluate(() => (window as any).plugincircuitReceive({ kind: "event", topic: "picker.token", data: { load: 1, token: "old", error: "" } }))
check((await src())!.endsWith("&access=pcp_2"), "a late answer for an earlier load is ignored", await src())

// a session's plugin that couldn't be downloaded
await page.evaluate(() => {
  const w = window as any
  w.setView("plugin")
  w.__patch("plugin", { ...w.__stores.plugin, status: "missing", message: "Your Plugin Circuit invite isn't valid", missing: { id: "a.b", name: "Tapa", vendor: "", sha256: "1", newer: false, invite: true } })
})
await app({ access: "rejected", hasInvite: true })
check((await visible("#enterInvite")) && !(await visible("#retryLoad")), "its card leads to the invite")
await shot("invite-missing-plugin")
// any other card keeps its buttons, however the invite is
let shown: any = { ...stores.plugin, status: "missing", plugin: null }
const plugin = (change: object) => page.evaluate((s: object) => (window as any).__patch("plugin", s), (shown = { ...shown, ...change }))
const buttons = async () => (await Promise.all(["#retryLoad", "#defaultsLoad", "#enterInvite", "#chooseAnother"].map(visible))).map(Number).join("")
await plugin({ message: "sha256 mismatch", missing: { id: "a.b", name: "Tapa", vendor: "", sha256: "1", newer: false, invite: false } })
check((await buttons()) === "1001", "missing for another reason: Retry and Choose another", await buttons())
await shot("invite-missing-other-reason")
await plugin({ status: "error", message: "", missing: { id: "", name: "", vendor: "", sha256: "", newer: true, invite: false } })
check((await buttons()) === "0001" && (await page.textContent("#missingTitle")) === "This session comes from a newer version", "a newer version's session: nothing to retry", await buttons())
await shot("newer-session")
const tapa = { id: "a.b", name: "Tapa", vendor: "Charlie Culbert", sha256: "1" }
await plugin({ status: "ready", message: "", missing: null, plugin: tapa, moduleError: "Tapa stopped", retried: false, kept: "" })
check((await buttons()) === "1001" && (await page.textContent("#missingText"))!.includes("with the settings of your session"), "a plugin that stopped", [await buttons(), await page.textContent("#missingText")])
await shot("stopped")
await plugin({ retried: true })
check((await buttons()) === "1101" && (await page.textContent("#missingText"))!.includes("the DAW's own knobs don't count"), "again: default settings as the second choice", await buttons())
await shot("stopped-again")
await page.click("#defaultsLoad")
await page.click("#retryLoad")
const loads = (await asked("plugin.load")).slice(-2)
check(loads[0]?.defaults === true && loads[0]?.pluginId === "a.b" && !("defaults" in (loads[1] ?? {})), "only that button asks for them", loads)
await plugin({ moduleError: "", retried: false, kept: "refused" })
check((await page.textContent("#status")) === "Settings not loaded" && (await page.getAttribute("#status", "title"))!.includes("change something in this window: the DAW's own knobs don't count"), "refused settings are named", await page.textContent("#status"))
await shot("settings-refused")
await plugin({ kept: "" })
check((await page.getAttribute("#status", "title")) === "", "until something is changed")
await plugin({ status: "missing", message: "Your Plugin Circuit invite isn't valid", plugin: null, moduleError: "", missing: { id: "a.b", name: "Tapa", vendor: "", sha256: "1", newer: false, invite: true } })
await page.click("#enterInvite")
check(await visible("#closed"), "with a click")

// the settings
await page.evaluate(() => (window as any).setView("settings"))
await page.click('.settings-tabs [data-tab="invite"]')
await app({ access: "valid", user: "lena", hasInvite: true })
check((await page.textContent("#inviteStatus")) === "Valid, you are lena.", "the settings say whose it is", await page.textContent("#inviteStatus"))
await shot("invite-settings")
await page.click("#inviteRemove")
await page.click("#inviteRemove")
check((await asked("app.setInvite")).pop()?.invite === "", "Remove, after a second click", await asked("app.setInvite"))

// the Build view, with the parts of the breadboard repo's dialog that matter
await page.route("**/build/index.html", (route: any) => route.fulfill({ contentType: "text/html", body: `<dialog id="publish" open>
  <p id="about">Everyone who can open <span id="publish-api"></span> can load it.</p><div class="fields"><input name="user"></div>
  <label><input type="checkbox" name="rights"> Mine</label><button data-publish="export">Save as file</button><button data-publish="upload">Upload</button></dialog>` }))
await app({ access: "valid", uploads: false, hasInvite: true })
await page.evaluate(() => (window as any).setView("build"))
const build = page.frameLocator("#builder")
await build.locator("#uploads-closed").waitFor()
const uploadParts = async () => Promise.all(['[data-publish="upload"]', "#about", '[name="user"]', '[name="rights"]'].map((s) => build.locator(s).isVisible()))
check((await uploadParts()).every((v) => !v) && (await build.locator('[data-publish="export"]').isVisible()), "uploads closed: a sentence instead, and Save as file", await uploadParts())
await app({ access: "open", uploads: true })
check((await uploadParts()).every(Boolean) && !(await build.locator("#uploads-closed").isVisible()), "open: the upload is there", await uploadParts())
await page.evaluate(() => (window as any).setView("settings"))

// a tester's report
await page.click('.settings-tabs [data-tab="support"]')
check((await page.textContent("#version")) === "Plugin Circuit 0.1.0 (test)", "the support page names the version", await page.textContent("#version"))
await page.click("#saveReport")
await page.waitForTimeout(50)
check((await page.textContent("#reportNote")) === "Saved: Plugin Circuit report.txt", "and saves a report", await page.textContent("#reportNote"))
check(!(await visible("#olderCopies")), "no other copies")
await app({ olderCopies: ["~/Library/Audio/Plug-Ins/VST3/PluginCircuit.vst3"] })
check((await page.textContent("#olderCopies"))!.includes("~/Library/Audio/Plug-Ins/VST3/PluginCircuit.vst3") && (await visible("#olderCopies")), "a copy in the user's folder is named")
await shot("support")

console.log(failures ? `${failures} failure(s)` : "PASS: the invite")
await browser.close()
host.stop()
process.exit(failures ? 1 : 0)
