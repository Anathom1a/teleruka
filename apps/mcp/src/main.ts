#!/usr/bin/env node
import { parseArgs } from "node:util";
import { VERSION } from "./version.js";
import { createInterface } from "node:readline/promises";
import { Writable } from "node:stream";
import {
  serveStdio,
  StdioServerTransport,
} from "@modelcontextprotocol/server/stdio";
import { DeviceStore, type Device } from "./store.js";
import { Sessions } from "./sessions.js";
import { BrowserPanel, pairBrowser, openURL } from "./browser.js";
import { createServer } from "./server.js";
import { TerminalPanel } from "./terminal.js";
import { terminalView } from "./terminal-view.js";
import {
  panel,
  browserLaunch,
  parse,
  Failure,
  failure,
  uiConnect,
  videoOptions,
  unlockPassword,
  type Panel,
} from "./common.js";

async function setup(store: DeviceStore, view?: string) {
  if (!process.stdin.isTTY || !process.stdout.isTTY)
    throw new Failure("SETUP_REQUIRES_TERMINAL");
  if (view) {
    const url = await pairBrowser(store.directory, view);
    if (!url) throw new Failure("PANEL_NOT_FOUND");
    if (await openURL(url)) process.stdout.write("Страница подключения открыта в браузере.\n");
    else
      process.stdout.write(
        `Откройте в браузере на этом компьютере одноразовую ссылку (действует 60 секунд, не пересылайте её в чат):\n${url}\n`,
      );
    return;
  }
  let hidden = false;
  const output = new Writable({
    write(chunk, _encoding, done) {
      if (!hidden) process.stdout.write(chunk);
      done();
    },
  });
  const rl = createInterface({
    input: process.stdin,
    output,
    terminal: true,
    historySize: 0,
  });
  const question = async (label: string) => (await rl.question(label)).trim();
  try {
    const config = await store.config();
    process.stdout.write(
      "Teleruka MCP · настройка компьютера\nПароль хранится только в диспетчере учётных данных Windows, не в файле настроек.\n",
    );
    const name = await question("Название компьютера: ");
    const previous = config.devices.find((d) => d.alias === name);
    const device = previous?.device_id ?? (await question("Номер компьютера (9 цифр): "));
    const server =
      previous?.server ??
      ((await question(`Сервер [${config.server}]: `)) || config.server);
    const port =
      previous?.port ??
      Number((await question(`Порт [${config.port}]: `)) || config.port);
    const permission = await question(
      "Подключаться автоматически? [n / observe / control]: ",
    );
    const environment = await question(
      "Переменная окружения с паролем (пусто — диспетчер учётных данных): ",
    );
    let password: string | undefined;
    if (!environment) {
      hidden = true;
      process.stdout.write("Пароль (ввод скрыт, можно пусто): ");
      try {
        password = await rl.question("");
      } finally {
        hidden = false;
        process.stdout.write("\n");
      }
    }
    parse(uiConnect, {
      device_id: device,
      label: name,
      server,
      port,
      password,
    });
    const d: Device = {
      alias: name,
      device_id: device,
      server,
      port,
      ...(permission === "observe" || permission === "control"
        ? { authorization: permission }
        : {}),
      ...(environment
        ? { credential: "environment", environment_variable: environment }
        : {}),
      ...(previous?.unlock_credential ? {
        unlock_credential: previous.unlock_credential,
        unlock_environment_variable: previous.unlock_environment_variable,
      } : {}),
    };
    let unlockSecret: string | undefined;
    if ((await question("Сохранить пароль экрана блокировки для автоматической разблокировки? [y/N]: ")).toLowerCase() === "y") {
      const variable = await question("Переменная окружения с паролем блокировки (пусто — диспетчер учётных данных): ");
      if (variable) {
        d.unlock_credential = "environment";
        d.unlock_environment_variable = variable;
      } else {
        hidden = true;
        process.stdout.write("Пароль экрана блокировки (ввод скрыт): ");
        try { unlockSecret = parse(unlockPassword, await rl.question("")); }
        finally { hidden = false; process.stdout.write("\n"); }
      }
    }
    await store.save(d, password, unlockSecret);
    password = undefined;
    unlockSecret = undefined;
    process.stdout.write(
      "Сохранено. Агент увидит компьютер через teleruka_list_devices; для автоподключения нужны разрешение и пароль.\n",
    );
  } finally {
    hidden = false;
    rl.close();
  }
}
async function main() {
  const { values, positionals } = parseArgs({
    allowPositionals: true,
    strict: true,
    options: {
      stdio: { type: "boolean" },
      panel: { type: "string" },
      "browser-launch": { type: "string" },
      "video-path": { type: "string" },
      "video-decoder": { type: "string" },
      "config-dir": { type: "string" },
      "native-binary": { type: "string" },
      "open-panel": { type: "boolean" },
      view: { type: "string" },
      "cell-aspect": { type: "string" },
      help: { type: "boolean" },
      version: { type: "boolean" },
    },
  });
  if (values.version) {
    process.stdout.write(`${VERSION}\n`);
    return;
  }
  if (values.help || !positionals.length) {
    process.stdout.write(
      "teleruka-mcp serve --stdio [--panel auto|apps|browser|terminal|off] [--browser-launch auto|host|system] [--video-path browser|minirtc] [--video-decoder auto|software] [--config-dir directory]\nDefaults: --panel=auto --browser-launch=auto (Codex/DeepSeek Harness: host sidebar browser; other clients: local environment/system browser)\nExplicit host sidebar: --panel=browser --browser-launch=host\nSystem browser: --panel=browser --browser-launch=system\nteleruka-mcp view --view VIEW_ID [--config-dir directory] [--cell-aspect 0.5]\nteleruka-mcp setup [--config-dir directory]\nteleruka-mcp setup --open-panel --view VIEW_ID [--config-dir directory]\nDevelopment: --native-binary /absolute/path/to/crossdesk-cli\n",
    );
    return;
  }
  if (positionals.length !== 1 || !["serve", "setup", "view"].includes(positionals[0]!))
    throw new Failure("INVALID_COMMAND");
  const store = new DeviceStore(
    values["config-dir"] ?? process.env.CROSSDESK_MCP_CONFIG_DIR,
  );
  await store.initialize();
  if (positionals[0] === "view") {
    if (!values.view) throw new Failure("VIEW_REQUIRED");
    await terminalView(store.directory, values.view, Number(values["cell-aspect"] ?? 0.5));
    return;
  }
  if (positionals[0] === "setup") {
    if (values["open-panel"] && !values.view)
      throw new Failure("VIEW_REQUIRED");
    await setup(store, values["open-panel"] ? values.view : undefined);
    return;
  }
  if (!values.stdio) throw new Failure("STDIO_REQUIRED");
  const config = await store.config();
  const policy: Panel = parse(
    panel,
    values.panel ?? config.panel,
  );
  const launch = parse(browserLaunch, values["browser-launch"] ?? "auto");
  // Other explicit panel policies do not use the browser launch default.
  // auto resolves per client when a browser panel is opened.
  if (values["browser-launch"] === "host" && !["auto", "browser"].includes(policy))
    throw new Failure("BROWSER_LAUNCH_REQUIRES_BROWSER");
  const sessions = new Sessions(
    store,
    policy,
    values["native-binary"] ?? process.env.CROSSDESK_NATIVE_BINARY,
    parse(videoOptions, {
      decode_path: values["video-path"] ?? config.video.decode_path,
      decoder: values["video-decoder"] ?? config.video.decoder,
    }),
  );
  const browser = new BrowserPanel(sessions, launch);
  const terminal = new TerminalPanel(sessions);
  const handle = serveStdio(() => createServer(sessions, browser, terminal), {
    transport: new StdioServerTransport(),
    onerror: () => process.stderr.write("teleruka-mcp: protocol error\n"),
  });
  let closing = false;
  const close = async () => {
    if (closing) return;
    closing = true;
    await terminal.close();
    await browser.close();
    await sessions.close();
    await handle.close();
  };
  process.stdin.once("end", () => {
    void close();
  });
  for (const signal of ["SIGINT", "SIGTERM", "SIGHUP"] as const)
    process.once(signal, () => {
      void close().finally(() => {
        process.exitCode = 0;
      });
    });
  process.once("uncaughtException", () => {
    process.stderr.write("teleruka-mcp: INTERNAL_ERROR\n");
    void close().finally(() => {
      process.exitCode = 1;
    });
  });
}
main().catch((error) => {
  const result = failure(error);
  process.stderr.write(`teleruka-mcp: ${result.code}${result.reason ? ` (${result.reason})` : ""}\n`);
  process.exitCode = 1;
});
