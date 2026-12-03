// Exercise the real embedded companion with bounded, local HTTP test responses.
const fs = require("node:fs");
const path = require("node:path");
const http = require("node:http");
const assert = require("node:assert/strict");
const { chromium } = require(process.env.PLAYWRIGHT_CORE || "playwright-core");
const html = fs.readFileSync(path.join(__dirname, "../src/embed/paired_upload.html"));
const epub = fs.readFileSync(path.join(__dirname, "../src/embed/rr-a.epub"));
async function test(width, browser, screenshots) {
  const receipts = new Map();
  let allowUpload;
  const uploadGate = new Promise(resolve => { allowUpload = resolve; });
  const token = "c".repeat(32);
  const server = http.createServer(async (req, res) => {
    const body = [];
    for await (const chunk of req) body.push(chunk);
    const reply = (status, value) => {
      res.writeHead(status, {"Content-Type": "application/json"});
      res.end(JSON.stringify(value));
    };
    if (req.url === "/") {
      res.writeHead(200, {"Content-Type": "text/html"}); res.end(html);
    } else if (req.url === "/pair" && req.method === "POST") {
      if (Buffer.concat(body).toString() !== "735126") return reply(403, {error:"Pairing failed."});
      reply(200, {token});
    } else if (req.headers.authorization !== "Bearer " + token) {
      reply(403, {error:"Pair again."});
    } else if (req.url === "/status") {
      const id = req.headers["x-request-id"];
      reply(200, id ? receipts.get(id) || {state:"unknown"} : {available: 2 ** 28, remaining: 840});
    } else if (req.url === "/intake") {
      await uploadGate;
      assert.deepEqual(Buffer.concat(body), epub);
      const id = req.headers["x-request-id"];
      assert.match(id, /^[0-9a-f]{32}$/);
      const receipt = {state:receipts.size ? "duplicate" : "added", digest:"a".repeat(64)};
      receipts.set(id, receipt);
      reply(200, receipt);
    } else if (req.url === "/end") {
      reply(200, {state:"ended"});
    } else {
      reply(404, {error:"Unknown endpoint."});
    }
  });
  await new Promise(resolve => server.listen(0, "127.0.0.1", resolve));
  const context = await browser.newContext({viewport:{width, height:720}});
  let page = await context.newPage();
  const bugs = [];
  page.on("pageerror", error => bugs.push(error.message));
  async function frame(id) {
    assert.equal(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth), true);
    if (screenshots) await page.locator("main").screenshot({path:path.join(screenshots, id+"-"+width+".png")});
  }
  try {
    await page.goto("http://127.0.0.1:"+server.address().port);
    await frame("B01");
    await page.locator("#code").fill("111111");
    await page.locator("#pairForm button").click();
    await page.getByText("Pairing failed.").waitFor();
    await page.locator("#code").fill("735126");
    await page.locator("#pairForm button").click();
    await page.locator("#select").waitFor();
    assert.equal(await page.locator("#start").isDisabled(), true);
    await page.locator("#files").setInputFiles({name:"not-a-book.pdf", mimeType:"application/pdf", buffer:epub});
    await page.getByText(/Choose an EPUB between/).waitFor();
    await page.locator("#files").setInputFiles(["The Paper Moon.epub","River Notes.epub"].map(name =>
      ({name, mimeType:"application/epub+zip", buffer:epub})));
    await frame("B02");
    await page.locator("#start").click();
    await page.getByText(/Bytes sent/).waitFor();
    await frame("B03");
    allowUpload();
    await page.locator("#result").waitFor();
    await page.getByText("Added to Library", {exact:true}).waitFor();
    await page.getByText("Already in Library", {exact:true}).waitFor();
    await frame("B04");
    await page.reload();
    await page.getByText("Added to Library", {exact:true}).waitFor();
    const ids = await page.evaluate(() => JSON.parse(localStorage.getItem("readerReceiptIds")));
    assert.deepEqual([...ids].sort(), [...receipts.keys()].sort());
    const url = page.url();
    await page.close();
    page = await context.newPage();
    page.on("pageerror", error => bugs.push(error.message));
    await page.goto(url);
    await page.locator("#pairForm").waitFor();
    assert.equal(await page.evaluate(() => sessionStorage.getItem("readerPair")), null);
    await page.locator("#code").fill("735126");
    await page.locator("#pairForm button").click();
    await page.getByText("Added to Library", {exact:true}).waitFor();
    await page.getByText("Already in Library", {exact:true}).waitFor();
    assert.equal(receipts.size, 2);
    await page.locator("#result .end").click();
    await page.locator("#closed").waitFor();
    assert.equal(await page.evaluate(() => sessionStorage.getItem("readerPair")), null);
    assert.deepEqual(bugs, []);
  } finally {
    allowUpload(); await context.close(); server.closeAllConnections();
    await new Promise(resolve => server.close(resolve));
  }
}
(async () => {
  const screenshots=process.argv[2];
  if (screenshots) fs.mkdirSync(screenshots,{recursive:true});
  const browser=await chromium.launch({headless:true});
  try { for (const width of [960,360]) await test(width,browser,screenshots); }
  finally { await browser.close(); }
  console.log("PASS paired companion at 960 and 360 px, real browser file handling, status recovery, receipts, and end session");
})().catch(error => { console.error(error.message); process.exitCode=1; });
