/**
 * Konvoy's extension for omp. Konvoy adds `--extension <this file>` to an omp pane's
 * command. Outside a Konvoy pane (KONVOY_PANE unset), or when Konvoy is gone, it does
 * nothing. It does six things:
 *
 * 1. Events. It tells Konvoy what the session is doing, as Konvoy's hook does for
 *    Claude Code; omp runs no Claude Code hooks. It appends one line per event to the
 *    pane's event file, in the hook's format:
 *      time  event  session_id  tool_name  notification_type  config_dir  background_tasks
 *    omp's title tells Konvoy whether omp works. These events say which chat runs (for
 *    restart and restore), what a dialog waits for, and when the turn and the
 *    background jobs it left are over.
 *
 * 2. Binding. The session may only use the login of the pane's account, as a Claude
 *    Code pane does: the Claude login in the account's config dir (KONVOY_ACCOUNT_DIR),
 *    else the account's OmpLogin (KONVOY_OMP_LOGIN). omp's ranking never moves it to
 *    another login, not even when this one hits its limit. omp may still spend a saved
 *    reset on this login, as its claudeResets settings allow. Konvoy starts omp only
 *    once it has found that login in omp; should it be missing anyway, the session can
 *    reach no Claude login until it is there (a /login in the pane). Requests that omp
 *    sends under a provider session id of its own are bound at their first request,
 *    which may still go out on another login: omp picks a request's login before
 *    extensions see the request. Those are its side agents' (the advisor), and the
 *    main chat's after a /clear or /fresh, which give it a new random id that omp
 *    tells extensions of only in that request. A session lifts its bindings, its side
 *    agents' too, when it ends.
 *
 * 3. Handoff. A prompt cache belongs to one login and lasts at most an hour, so a long
 *    chat that waits out a limit, or moves to another account, is sent again in full.
 *    Once the login has used KONVOY_OMP_HANDOFF_AT_5H percent of its 5 hour window or
 *    KONVOY_OMP_HANDOFF_AT_7D percent of its 7 day window and the chat holds at least
 *    KONVOY_OMP_HANDOFF_MIN_TOKENS tokens, the
 *    extension runs omp's handoff compaction after the turn, also in the middle of a
 *    run, while the login still serves and its cache is warm. omp writes the handoff
 *    in the background and applies it between two turns. What is sent again later is
 *    the handoff document and the latest messages. The numbers come from the
 *    rate-limit headers of the latest answer, else omp's usage report; a login that
 *    has already hit its limit gets no handoff, which would be refused too. Subagents
 *    (task tool, vibe workers) are checked alike while they run, not after the answer
 *    that ends their run: a task subagent is done then, and a vibe worker waits for
 *    its next directive. A session that ends no turn, as it waits for its subagents,
 *    its background jobs or its user, or runs a long tool call, is checked once the
 *    window shows past the mark in an answer of any session of the omp process, or in
 *    omp's usage report, as long as its cache is warm: its latest answer came in this
 *    omp process, on the pane's login and from the model it still runs, and the cache
 *    has not run out since. A handoff would send the whole chat again otherwise. The
 *    pane then also tells the user, once per window, also when no chat is handed off,
 *    and once more when the window is used up.
 *
 * 4. Usage. It writes the login's 5 hour and 7 day windows and saved resets as the
 *    pane's report for Konvoy's usage helper, as konvoy-statusline does for Claude
 *    Code, under the account's key (KONVOY_ACCOUNT_KEY): from the rate-limit headers
 *    of each Claude answer of any session (when they change, else once a minute at
 *    most), so the usage bar shows the numbers the handoff goes by, and from omp's
 *    usage report after each run and every 5 minutes. omp caches those reports per
 *    login for 5 minutes, shared by all omp processes, and fetches fresh numbers when
 *    the extension asks for one after that. A report says when its numbers are from
 *    (the answer, or omp's fetch), so the helper ranks it by that time; an omp report
 *    older than the latest headers is not written.
 *
 * 5. Pauses. When omp waits a minute or longer before it retries a request (a used-up
 *    window with omp's retry.waitForUsageReset, or a long retry-after), its run stays
 *    open and its title spins, though nothing happens until then. The extension sends
 *    a Paused event with the end of the wait (epoch seconds) in the background_tasks
 *    field, and a Resumed event when the retry ends, done or cancelled. Subagents
 *    count too: the main session waits for them meanwhile.
 */
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import type { SessionRestrictionLease } from "@oh-my-pi/pi-ai";
import type { ExtensionAPI, ExtensionContext } from "@oh-my-pi/pi-coding-agent";

// Claude Code's names for the kinds of background tasks, which Konvoy shows.
const JOB_KINDS: Record<string, string> = { bash: "shell", task: "subagent" };

// A list of background jobs that turns empty must stay empty this long before the pane
// counts as done: a finished job often resumes the session right away.
const QUIET_MS = 4000;
const POLL_MS = 2000;
const USAGE_EVERY_MS = 5 * 60_000;
// How long the end of a turn waits for omp's usage numbers before it skips the handoff
// check. They are usually cached; a fetch that hangs must not keep the pane working.
const USAGE_WAIT_MS = 5000;

// omp's provider id for Claude, and the windows of a Claude login that block it: omp's
// id of each, its name in the rate-limit headers of a Claude answer, and its name for
// the user.
const PROVIDER = "anthropic";
const WINDOWS = [
	{ id: "anthropic:5h", header: "5h", label: "5 hour" },
	{ id: "anthropic:7d", header: "7d", label: "7 day" },
];
// The rate-limit headers of an answer this old count as absent: the handoff check then
// reads omp's usage report.
const HEADERS_FRESH_MS = 2 * 60_000;
// A wait before a retry at least this long shows the pane paused. omp's own backoff
// stays below 10 s; a wait for a window's reset takes minutes to days.
const PAUSE_MS = 60_000;
// What omp takes for the lifetime of a prompt cache its catalog names none for.
const CACHE_DEFAULT_S = 300;

const lower = (value: unknown): string => (typeof value === "string" ? value.trim().toLowerCase() : "");

export interface Login {
	email: string;
	org: string;
	accountId: string;
}

// The same login: the same email, and the same organization where both name one.
export function sameLogin(a: Login, b: Login): boolean {
	return a.email === b.email && (!a.org || !b.org || a.org === b.org);
}

// An OmpLogin: an email, or <email>|org:<id>, with or without omp's "email:" in front, as
// Konvoy reads it. Organization names are not taken.
export function parseOmpLogin(text: string | undefined): Login | undefined {
	let rest = (text ?? "").trim();
	if (rest.toLowerCase().startsWith("email:")) rest = rest.slice(6);
	const [email = "", ...more] = rest.split("|");
	const login: Login = { email: lower(email), org: "", accountId: "" };
	if (!login.email.includes("@") || /\s/.test(login.email)) return undefined;
	for (const part of more) {
		const value = part.trim();
		if (!value.toLowerCase().startsWith("org:") || login.org) return undefined;
		login.org = lower(value.slice(4));
		if (!login.org) return undefined;
	}
	return login;
}

// The account's Claude Code login. Claude Code keeps it in <config dir>/.claude.json,
// or in ~/.claude.json for the default ~/.claude.
export function accountLogin(dir: string): Login | undefined {
	const files = [path.join(dir, ".claude.json")];
	if (path.resolve(dir) === path.join(os.homedir(), ".claude")) files.push(path.join(os.homedir(), ".claude.json"));
	for (const file of files) {
		try {
			const account = JSON.parse(fs.readFileSync(file, "utf8"))?.oauthAccount;
			const login = { email: lower(account?.emailAddress), org: lower(account?.organizationUuid), accountId: lower(account?.accountUuid) };
			if (login.email && login.org) return login;
		} catch {
			// Missing or unreadable: try the next one.
		}
	}
	return undefined;
}

interface Amount {
	used?: number;
	limit?: number;
	usedFraction?: number;
	remainingFraction?: number;
	unit?: string;
}

// As omp's resolveUsedFraction.
function usedFraction(amount: Amount | undefined): number | undefined {
	if (!amount) return undefined;
	if (amount.usedFraction !== undefined) return amount.usedFraction;
	if (amount.used !== undefined && amount.limit !== undefined && amount.limit > 0) return amount.used / amount.limit;
	if (amount.unit === "percent" && amount.used !== undefined) return amount.used / 100;
	if (amount.remainingFraction !== undefined) return Math.max(0, 1 - amount.remainingFraction);
	return undefined;
}

interface Report {
	provider: string;
	metadata?: Record<string, unknown>;
	limits: { id: string; amount: Amount; status?: string; window?: { resetsAt?: number } }[];
	resetCredits?: {
		availableCount?: number;
		credits?: { expiresAt?: string; remainingCount?: number; status?: string }[];
	};
}

// A login's usage report, matched as omp matches them: the org, then the account id,
// else the email. A login known without its org (stored before omp kept orgs) skips
// the org.
export function loginReport<R extends Report>(reports: readonly R[] | null | undefined, login: Login): R | undefined {
	return reports?.find(report => {
		const meta = report.metadata ?? {};
		if (report.provider !== PROVIDER || (login.org && lower(meta.orgId) !== login.org)) return false;
		const accountId = lower(meta.accountId);
		return login.accountId && accountId ? accountId === login.accountId : lower(meta.email) === login.email;
	});
}

// One window of a login: omp's id, percent used, the reset in epoch milliseconds where
// known, and whether it is used up, which blocks the login until the reset.
export interface LimitWindow {
	id: string;
	percent: number;
	resetsAt: number | undefined;
	exhausted: boolean;
}

// The login's windows in its usage report.
export function reportWindows(report: Report): LimitWindow[] {
	const windows: LimitWindow[] = [];
	for (const { id } of WINDOWS) {
		const limit = report.limits.find(entry => entry.id === id);
		const used = usedFraction(limit?.amount);
		if (!limit || used === undefined) continue;
		const resetsAt = limit.window?.resetsAt;
		windows.push({ id, percent: used * 100, resetsAt: typeof resetsAt === "number" ? resetsAt : undefined, exhausted: limit.status === "exhausted" || used >= 1 });
	}
	return windows;
}

// The login's windows in the rate-limit headers of a Claude answer, read as omp's
// parseClaudeRateLimitHeaders reads them: anthropic-ratelimit-unified-<5h|7d>-utilization
// is the fraction used, -reset the reset in epoch seconds. omp hands extensions the
// header names in lower case.
export function headerWindows(headers: Readonly<Record<string, string>> | undefined): LimitWindow[] {
	const windows: LimitWindow[] = [];
	for (const { id, header } of WINDOWS) {
		const used = headerNumber(headers?.[`anthropic-ratelimit-unified-${header}-utilization`]);
		if (used === undefined) continue;
		const reset = headerNumber(headers?.[`anthropic-ratelimit-unified-${header}-reset`]);
		windows.push({ id, percent: used * 100, resetsAt: reset !== undefined && reset > 0 ? reset * 1000 : undefined, exhausted: used >= 1 });
	}
	return windows;
}

// A header's number, as omp's toNumber reads it.
function headerNumber(text: string | undefined): number | undefined {
	if (!text?.trim()) return undefined;
	const value = Number(text);
	return Number.isFinite(value) ? value : undefined;
}

// Names a window until it resets: its id and its reset to the minute. The headers and
// omp's usage report can give the same reset a second apart, and resets fall on whole
// minutes.
export function windowKey(window: LimitWindow): string {
	return `${window.id}|${window.resetsAt === undefined ? "" : Math.round(window.resetsAt / 60_000)}`;
}

// The reset of each window as the headers or omp's usage report last gave it, for the
// whole omp process.
const knownResets = new Map<string, number>();

// The windows, each with its reset: one shown without it (omp's report leaves it out
// at times) takes the one known for it while that lies ahead, so a window has one key
// whichever source shows it.
export function withKnownResets(windows: readonly LimitWindow[], now = Date.now(), known = knownResets): LimitWindow[] {
	return windows.map(window => {
		if (window.resetsAt !== undefined) {
			if (window.resetsAt > now) known.set(window.id, window.resetsAt);
			return window;
		}
		const reset = known.get(window.id);
		return reset !== undefined && reset > now ? { ...window, resetsAt: reset } : window;
	});
}

// The reset of each window in the login's own usage report, which omp matches to the
// login, for the whole omp process.
const reportResets = new Map<string, number>();

// Whether the windows in an answer's headers can be the login's: every reset the
// login's usage report gives for a window that has not reset yet matches theirs to
// the minute. An answer served by another login (a request omp sent under a session
// id the extension had not bound yet) shows that login's resets.
export function loginResets(windows: readonly LimitWindow[], now = Date.now(), known = reportResets): boolean {
	return windows.every(window => {
		const reset = known.get(window.id);
		return reset === undefined || reset <= now || window.resetsAt === undefined || Math.abs(window.resetsAt - reset) <= 60_000;
	});
}

// The windows of the login's usage report, whose resets are taken as the login's.
function fromReport(windows: LimitWindow[], now = Date.now()): LimitWindow[] {
	for (const window of windows) if (window.resetsAt !== undefined && window.resetsAt > now) reportResets.set(window.id, window.resetsAt);
	return withKnownResets(windows, now);
}

// The provider session id and the account a Claude request goes out under: omp puts
// both in the request's metadata.user_id, a JSON text, as Claude Code does.
export function requestIdentity(payload: unknown): { session: string; account: string } | undefined {
	const userId = field(field(payload, "metadata"), "user_id");
	if (typeof userId !== "string") return undefined;
	let parsed: unknown;
	try {
		parsed = JSON.parse(userId);
	} catch {
		return undefined;
	}
	const session = field(parsed, "session_id");
	return typeof session === "string" && session ? { session, account: lower(field(parsed, "account_uuid")) } : undefined;
}

// What the login's windows call for: the first one used up, which blocks the login
// until it resets (a handoff would be refused as well), else the first one past its
// mark in `marks` (percent by window id; a window without a mark above 0 has none).
export function windowPastMark(windows: readonly LimitWindow[], marks: Readonly<Record<string, number>>): LimitWindow | undefined {
	return windows.find(window => window.exhausted) ?? windows.find(window => (marks[window.id] ?? 0) > 0 && window.percent >= marks[window.id]);
}

// The login's windows with `trigger`, a window that showed past the mark elsewhere (in
// another session's answer, or in omp's usage report), in place of the same window
// where it shows more of it used: this session's view may lag behind.
export function withTrigger(windows: readonly LimitWindow[], trigger: LimitWindow | undefined): readonly LimitWindow[] {
	if (!trigger) return windows;
	const same = windows.find(window => window.id === trigger.id);
	if (!same) return [...windows, trigger];
	return same.percent >= trigger.percent ? windows : windows.map(window => (window === same ? trigger : window));
}

// One window of a report as Konvoy's usage helper takes it: percent used, and the reset
// in epoch seconds.
export function windowFigures(report: Report, id: string): { percent: number; resets_at: number | null } | null {
	const limit = report.limits.find(entry => entry.id === id);
	const used = usedFraction(limit?.amount);
	if (used === undefined) return null;
	const resetsAt = limit?.window?.resetsAt;
	return { percent: Math.round(used * 1000) / 10, resets_at: typeof resetsAt === "number" ? Math.round(resetsAt / 1000) : null };
}

// The login's saved resets: how many it has banked, as omp's usage display counts them,
// when the first of them expires, and in `expiring` the expiry (epoch seconds) and
// resets of each credit, soonest first, so the helper can take off those that expire
// before the next report.
export interface SavedResets {
	available: number;
	expires_at: number | null;
	expiring: [number, number][];
}

export function savedResets(report: Report, now = Date.now()): SavedResets | undefined {
	const credits = report.resetCredits;
	if (typeof credits?.availableCount !== "number") return undefined;
	const expiring: [number, number][] = [];
	for (const credit of credits.credits ?? []) {
		if (!credit.expiresAt || credit.status === "redeemed") continue;
		// A credit that leaves its count out holds one reset.
		const count = Math.trunc(credit.remainingCount ?? 1);
		const at = Date.parse(credit.expiresAt);
		if (count > 0 && Number.isFinite(at) && at > now) expiring.push([Math.round(at / 1000), count]);
	}
	expiring.sort((a, b) => a[0] - b[0]);
	return { available: Math.max(0, Math.trunc(credits.availableCount)), expires_at: expiring[0]?.[0] ?? null, expiring };
}

// A field of a value read from omp's events or session entries, whose shapes the
// extension does not import; undefined where there is none.
const field = (value: unknown, key: string): unknown => (value !== null && typeof value === "object" ? Reflect.get(value, key) : undefined);

// What an answer says about the login: "limited" for a 429 (the login has hit its
// limit), "served" for one that went through, undefined for one cut short or failed
// otherwise.
export function answerOutcome(message: unknown): "limited" | "served" | undefined {
	if (field(message, "role") !== "assistant") return undefined;
	const stop = field(message, "stopReason");
	if (stop === "aborted") return undefined;
	if (stop !== "error") return "served";
	// omp keeps the HTTP status of a failed request; the text covers one it left out.
	if (field(message, "errorStatus") === 429) return "limited";
	const error = field(message, "errorMessage");
	return typeof error === "string" && /\b429\b|rate_limit_error/.test(error) ? "limited" : undefined;
}

// The prompt cache a session's latest answer left: when its request went out, the model
// it belongs to, and whether it is of the kind that lasts an hour, not 5 minutes.
export interface PromptCache {
	at: number;
	model: string;
	long: boolean;
}

// The cache an answer that went through left, undefined for one that cached nothing. An
// answer says which kind it wrote (omp's usage.cttl); one that only read the cache keeps
// the kind of the one before.
export function cacheOf(message: unknown, before: PromptCache | undefined): PromptCache | undefined {
	const at = field(message, "timestamp");
	const model = field(message, "model");
	const usage = field(message, "usage");
	const cached = Number(field(usage, "cacheRead") ?? 0) + Number(field(usage, "cacheWrite") ?? 0);
	if (field(message, "provider") !== PROVIDER || typeof at !== "number" || typeof model !== "string" || !(cached > 0)) return undefined;
	const written = field(usage, "cttl");
	const hour = Number(field(written, "ephemeral1h") ?? 0) > 0;
	const minutes = Number(field(written, "ephemeral5m") ?? 0) > 0;
	return { at, model, long: hour || (!minutes && before?.model === model && before.long) };
}

// Whether that cache still lasts, for the model the session runs now: Claude keeps one
// per model, and counts its lifetime from the last request that wrote or read it. The
// lifetimes are the model's, in seconds, as omp's catalog has them; omp takes 5 minutes
// for one it leaves out.
export function cacheLasts(
	cache: PromptCache | undefined,
	model: { id: string; promptCache?: { short?: number; long?: number } } | undefined,
	now = Date.now(),
): boolean {
	if (!cache || !model || cache.model !== model.id) return false;
	return now - cache.at < (model.promptCache?.[cache.long ? "long" : "short"] ?? CACHE_DEFAULT_S) * 1000;
}

// The names of the tools an answer calls; one that calls none ends its run.
const toolCalls = (message: unknown): string[] => {
	const content = field(message, "content");
	if (!Array.isArray(content)) return [];
	return content.filter(block => field(block, "type") === "toolCall").map(block => String(field(block, "name")));
};

// State of the whole omp process. omp imports the extension once and binds it to the
// main session and to each subagent anew (task tool, vibe workers, a revived one too),
// so all of them share what follows, and all of them use the pane's one login. A
// subagent in a worktree of its own loads the extension anew, as a module apart, and
// keeps state of its own.

// The login's windows from the rate-limit headers of the latest Claude answer, when
// they came, and the login.
let latestHeaders: { at: number; login: Login; windows: LimitWindow[] } | undefined;
// Session and window (with its reset time) of each handoff done: one per window. A
// handoff that failed is tried again after the session's next turn.
const handedOff = new Set<string>();
// Each session's handoff check for a window past the mark that shows outside its
// turns, and the session and window of each handoff tried, which spends the check:
// one per window.
const checks = new Map<string, (window: LimitWindow) => void>();
const prompted = new Set<string>();
// Windows the pane told the user of, past the mark or used up, and how it tells.
const noticed = new Set<string>();
let notice: ((window: LimitWindow) => void) | undefined;
// Sessions of the omp process that wait before a retry, and when each wait ends.
const pauses = new Map<string, number>();

export default function konvoy(pi: ExtensionAPI): void {
	const pane = process.env.KONVOY_PANE;
	if (!pane) return;
	const runtime = process.env.XDG_RUNTIME_DIR || `/run/user/${process.getuid?.() ?? ""}`;
	const file = path.join(runtime, "konvoy", "events", pane);

	// omp binds every extension to each subagent too (task tool, clones); only the main
	// session is the pane's chat.
	const ownSession = (ctx: ExtensionContext): boolean => ctx.agent?.kind !== "sub" && ctx.mode === "tui";
	// A dialog shows wherever the session has the terminal UI, also a subagent's. One
	// without it is refused at once and never waits on screen.
	const showsDialog = (ctx: ExtensionContext): boolean => ctx.hasUI && ctx.mode === "tui";

	// ------------------------------------------------------------------ events

	// omp writes a session file only once the chat has an assistant message; until then
	// `omp --resume <id>` cannot find it. So the id goes out only once the file exists,
	// and a SessionStart without one tells Konvoy there is nothing to continue yet.
	const resumableId = (ctx: ExtensionContext): string => {
		const sessionFile = ctx.sessionManager.getSessionFile();
		return sessionFile && fs.existsSync(sessionFile) ? (ctx.sessionManager.getSessionId() ?? "") : "";
	};

	const write = (ctx: ExtensionContext, event: string, tool = "", tasks = ""): void => {
		// Konvoy creates the file when it opens the pane.
		if (!fs.existsSync(file)) return;
		const time = (Date.now() / 1000).toFixed(3);
		// A subagent's dialog leaves the id out: the pane's chat is the main session's.
		const id = ctx.agent?.kind === "sub" ? "" : resumableId(ctx);
		const line = [time, event, id, tool, "", "", tasks].join("\t");
		try {
			fs.appendFileSync(file, `${line}\n`);
		} catch {
			// Konvoy closed the pane meanwhile.
		}
	};

	const runningJobs = (ctx: ExtensionContext): string[] =>
		(ctx.getAsyncJobSnapshot()?.running ?? []).map(job => JOB_KINDS[job.type] ?? job.type);

	// After a turn that left background jobs, report each change of their list, and an
	// empty list once it has stayed empty for a while.
	let timer: ReturnType<ExtensionContext["setInterval"]> | undefined;
	const stopWatching = (ctx: ExtensionContext): void => {
		if (timer) ctx.clearTimer(timer);
		timer = undefined;
	};
	const watchJobs = (ctx: ExtensionContext, reported: string): void => {
		stopWatching(ctx);
		let emptySince = 0;
		timer = ctx.setInterval(() => {
			const now = runningJobs(ctx).join(",");
			if (now) {
				emptySince = 0;
				if (now !== reported) {
					reported = now;
					write(ctx, "Stop", "", now);
				}
				return;
			}
			emptySince ||= Date.now();
			if (Date.now() - emptySince >= QUIET_MS) {
				stopWatching(ctx);
				write(ctx, "Stop");
			}
		}, POLL_MS);
	};

	// ------------------------------------------------------------------ binding

	const accountName = process.env.KONVOY_ACCOUNT_NAME || "this pane's account";
	const accountDir = process.env.KONVOY_ACCOUNT_DIR;
	// Konvoy sets these for every omp pane; the config dir stays empty for an account
	// that runs omp only.
	const fromKonvoy = accountDir !== undefined || process.env.KONVOY_ACCOUNT_KEY !== undefined;
	// Konvoy's order: the Claude login decides, OmpLogin counts only without one.
	const claudeLogin = accountDir ? accountLogin(accountDir) : undefined;
	const configured = parseOmpLogin(process.env.KONVOY_OMP_LOGIN);
	const wanted = claudeLogin ?? configured;
	const ompLoginIgnored = Boolean(process.env.KONVOY_OMP_LOGIN?.trim()) && claudeLogin !== undefined && !(configured && sameLogin(configured, claudeLogin));
	// The stored login the sessions are bound to, once found.
	let login: Login | undefined;
	const bound = new Set<string>();
	// The lease of the latest restriction on each id the session bound: its own (a /new
	// or /resume gives the main session another) and its side requests'. Each lifts its
	// restriction when the session ends.
	const leases = new Map<string, SessionRestrictionLease>();
	const warned = new Set<string>();
	const warnOnce = (ctx: ExtensionContext, what: string, message: string): void => {
		if (warned.has(what) || !ctx.hasUI) return;
		warned.add(what);
		ctx.ui.notify(`Konvoy: ${message}`, "warning");
	};

	// omp's identity key for the login, as restrict() matches it. omp's credential
	// snapshot carries each stored login's key, worked out the way omp does (an older
	// login stored without its organization has the email alone), and Konvoy's check
	// matched the same keys. Exactly one key must match; an OmpLogin of an email alone
	// may match several organizations.
	const resolve = (ctx: ExtensionContext): { key: string; login: Login } | undefined => {
		if (!wanted) {
			warnOnce(ctx, "none", `${accountName} has no Claude login in its config dir and no OmpLogin, so this pane can reach no Claude login.`);
			return undefined;
		}
		const matches = new Map<string, { login: Login; accountId: string }>();
		for (const entry of ctx.modelRegistry.authStorage.credentials.snapshot().credentials) {
			if (entry.provider !== PROVIDER || entry.credential.type !== "oauth" || !entry.identityKey) continue;
			const stored = parseOmpLogin(entry.identityKey);
			if (stored && sameLogin(wanted, stored)) matches.set(entry.identityKey, { login: stored, accountId: lower(entry.credential.accountId) });
		}
		// An OmpLogin that names an organization takes the stored login of that
		// organization. An older login stored with the email alone matches it too, so
		// those count only when no login matches the organization exactly.
		const exact = [...matches].filter(([, match]) => match.login.org === wanted.org);
		const picks = wanted.org && exact.length ? exact : [...matches];
		const fromClaude = claudeLogin !== undefined; // wanted is the Claude login when set, else OmpLogin
		if (picks.length !== 1) {
			// Only an email alone matches several organizations; a Claude login always names its own.
			const source = fromClaude ? `the Claude login of ${accountName}` : "OmpLogin";
			const fix = wanted.org ? "" : " Add |org:<id> to OmpLogin (konvoy --omp-logins prints the lines).";
			const several = `omp has several logins for ${source}.${fix} This pane can reach no Claude login until that is resolved.`;
			warnOnce(
				ctx,
				"missing",
				picks.length === 0
					? `omp has no login for ${accountName}. Log in to it with /login, or this pane cannot reach Claude.`
					: several,
			);
			return undefined;
		}
		const [[key, match]] = picks;
		return {
			key,
			login: { email: match.login.email, org: match.login.org || wanted.org, accountId: wanted.accountId || match.accountId },
		};
	};

	// Each session restricts itself before its first request: the main session when it
	// starts or switches, a subagent when omp starts it (omp sends a subagent its own
	// session_start). Requests for a session (the handoff document too) use its id. A
	// login that cannot be found leaves the session no Claude login, and is looked for
	// again at its next run or request, so a /login in the pane takes effect without a
	// restart.
	const bind = (ctx: ExtensionContext): void => {
		if (!fromKonvoy) return;
		if (ompLoginIgnored) {
			warnOnce(ctx, "ignored", `the OmpLogin of ${accountName} differs from its Claude login and is ignored: this pane uses the Claude login.`);
		}
		const id = ctx.sessionManager.getSessionId();
		if (id) bindId(ctx, id);
	};
	const bindId = (ctx: ExtensionContext, id: string): void => {
		if (bound.has(id)) return;
		let found: { key: string; login: Login } | undefined;
		try {
			found = resolve(ctx);
		} catch (error) {
			pi.logger.warn("Konvoy: looking up the session's login failed", { error: String(error) });
		}
		try {
			// A restriction replaces the one before it on the id, whose lease then lifts nothing.
			leases.set(id, ctx.modelRegistry.authStorage.sessions.restrict(PROVIDER, id, found ? [found.key] : []));
			if (found) {
				login = found.login;
				bound.add(id);
			}
		} catch (error) {
			pi.logger.warn("Konvoy: binding the session to its login failed", { error: String(error) });
			warnOnce(ctx, "unbound", `omp could not be bound to the login of ${accountName}, so it may use any of its Claude logins. omp's log says why.`);
		}
	};
	// omp sends some requests under a provider session id of their own, which no event
	// names beforehand: its advisor and other side agents of a session, and the main
	// chat after a /clear or /fresh, which give it a new random id. Unbound, omp ranks
	// every stored login for them. The request names that id in its metadata, so it is
	// bound at its first request, which may still go out on another login: omp picks a
	// request's login before extensions see the request. It picks the login for each
	// request anew, so the ones after it stay on the pane's login.
	const bindRequest = (ctx: ExtensionContext, payload: unknown): void => {
		if (!fromKonvoy) return;
		const request = requestIdentity(payload);
		if (!request || request.session === ctx.sessionManager.getSessionId()) return;
		const known = bound.has(request.session);
		bindId(ctx, request.session);
		if (!known && login?.accountId && request.account && request.account !== login.accountId) {
			pi.logger.warn("Konvoy: a request under a new provider session id went out on another login before the id was bound", {
				session: request.session,
			});
		}
	};
	// A session that ends lifts its restrictions, as omp lifts a subagent's account
	// pools. A lease lifts only its own restriction, so one a revived session has put on
	// the same id since stays.
	const unbind = (ctx: ExtensionContext): void => {
		const sessions = ctx.modelRegistry.authStorage.sessions;
		for (const [id, lease] of leases) {
			try {
				sessions.unrestrict(PROVIDER, id, lease);
			} catch (error) {
				pi.logger.warn("Konvoy: lifting the session's binding failed", { error: String(error) });
			}
		}
		leases.clear();
		bound.clear();
	};

	// ------------------------------------------------------------------ usage

	const accountKey = process.env.KONVOY_ACCOUNT_KEY;
	const reportDir = path.join(runtime, "konvoy", "statusline");
	const reportFile = path.join(reportDir, `${pane}.json`);
	// The session to ask; the latest of the pane's own.
	let usageCtx: ExtensionContext | undefined;
	let usageTimer: ReturnType<ExtensionContext["setInterval"]> | undefined;

	// Written only when the numbers changed, and only while the pane is open: Konvoy
	// removes the event file and the report when it closes the pane, so a report that
	// comes in after that is dropped. "as_of" is when omp fetched the numbers, which
	// may be minutes before this report. Returns the login's windows in the report.
	const paneOpen = (): boolean => fs.existsSync(file) && fs.existsSync(reportDir);
	const reportUsage = async (ctx: ExtensionContext): Promise<LimitWindow[]> => {
		if (!accountKey || !login || !paneOpen()) return [];
		// omp's own sessions ask with the provider's base URL, and omp merges the
		// rate-limit headers of their answers into that entry, at most once a minute.
		// Asked without it, omp keeps a separate entry for the extension, up to 5 minutes
		// old, and fetches it apart.
		const reports = await ctx.modelRegistry.authStorage.usage.reports({ provider: PROVIDER, baseUrlResolver: provider => ctx.modelRegistry.getProviderBaseUrl(provider) });
		const report = loginReport(reports as (Report & { fetchedAt?: number })[] | null, login);
		if (!report || !paneOpen()) return [];
		const doc = {
			account: accountKey,
			as_of: typeof report.fetchedAt === "number" ? Math.round(report.fetchedAt / 100) / 10 : undefined,
			five_hour: windowFigures(report, "anthropic:5h"),
			seven_day: windowFigures(report, "anthropic:7d"),
			resets: savedResets(report),
		};
		lastResets = doc.resets;
		// Numbers from a later answer's headers stay until omp's report is newer.
		if ((doc.five_hour || doc.seven_day) && !(headerReportAt > (doc.as_of ?? 0))) writeReport(JSON.stringify(doc));
		return fromReport(reportWindows(report));
	};
	// The pane's report from the rate-limit headers of an answer, so the usage bar shows
	// the numbers the handoff goes by, not omp's report of up to 5 minutes ago. Written
	// when the numbers change, else once a minute at most.
	let lastResets: SavedResets | undefined;
	let headerReportAt = 0;
	let headerFigures = "";
	const reportHeaders = (windows: readonly LimitWindow[]): void => {
		if (!accountKey || !paneOpen()) return;
		const figures = (id: string): { percent: number; resets_at: number | null } | null => {
			const window = windows.find(entry => entry.id === id);
			return window ? { percent: Math.round(window.percent * 10) / 10, resets_at: window.resetsAt === undefined ? null : Math.round(window.resetsAt / 1000) } : null;
		};
		const five_hour = figures("anthropic:5h");
		const seven_day = figures("anthropic:7d");
		if (!five_hour && !seven_day) return;
		const now = Date.now() / 1000;
		const text = JSON.stringify([five_hour, seven_day]);
		if (text === headerFigures && now - headerReportAt < 60) return;
		headerFigures = text;
		headerReportAt = now;
		try {
			// Saved resets not known yet stay out (JSON drops undefined): the helper keeps its own.
			writeReport(JSON.stringify({ account: accountKey, as_of: Math.round(now * 10) / 10, five_hour, seven_day, resets: lastResets }));
		} catch (error) {
			pi.logger.warn("Konvoy: the usage report failed", { error: String(error) });
		}
	};
	const writeReport = (text: string): void => {
		try {
			if (fs.readFileSync(reportFile, "utf8") === text) return;
		} catch {
			// Not written yet.
		}
		const temp = path.join(reportDir, `.report.${pane}.${process.pid}`);
		fs.writeFileSync(temp, text);
		fs.renameSync(temp, reportFile);
	};
	const reportUsageLater = (ctx: ExtensionContext): void => {
		usageCtx = ctx;
		if (usageTimer) return;
		usageTimer = ctx.setInterval(() => {
			// The report also shows a window that other panes or omp processes on this
			// login took past the mark while this one made no request.
			if (usageCtx) {
				void reportUsage(usageCtx)
					.then(pastMark)
					.catch(error => pi.logger.warn("Konvoy: the usage report failed", { error: String(error) }));
			}
		}, USAGE_EVERY_MS);
	};

	// ------------------------------------------------------------------ busy title

	// omp's title stays still during a compaction, so Konvoy would show the pane idle.
	// A hold puts omp's static working form in the title until it is released; holds
	// nest (a handoff is a compaction too), and the last release gives the title back.
	let busyHolds = 0;
	const holdBusy = (ctx: ExtensionContext): void => {
		if (busyHolds++ === 0) ctx.ui.setTitle(`π : ${ctx.sessionManager.getSessionName() || path.basename(ctx.cwd)}`);
	};
	const releaseBusy = (ctx: ExtensionContext): void => {
		if (busyHolds === 0) return;
		if (--busyHolds === 0) ctx.ui.setTitle(""); // gives the title back to omp
	};
	// A /compact or /handoff typed by hand. omp tells extensions only of its success,
	// so a failed one holds until the next input or run. Typed during a run, a plain
	// /compact waits in omp's queue until the run yields: the hold starts then, so the
	// run's dialogs still show. A /handoff runs at once in the background, so it is
	// not queued, and the title is left alone; the handoff check leaves it be until
	// it is done, or the next input, or a run omp does not go on with by itself.
	let manualCompactHeld = false;
	let manualCompactQueued = false;
	let manualHandoffRuns = false;
	// The last run ended with omp going on at once, so the next agent_start is its own.
	let runContinues = false;
	const releaseManualCompact = (ctx: ExtensionContext): void => {
		if (!manualCompactHeld) return;
		manualCompactHeld = false;
		releaseBusy(ctx);
	};
	const holdManualCompact = (ctx: ExtensionContext): void => {
		manualCompactQueued = false;
		if (manualCompactHeld) return;
		manualCompactHeld = true;
		holdBusy(ctx);
	};
	// Holds a run ends: omp's spinner shows the pane working then, and a held title
	// would hide the run's dialogs.
	const runEndsHold = new Set<() => void>();

	// ------------------------------------------------------------------ handoff

	// Percent of each window at which a session hands off; 0 never.
	const handoffMarks: Record<string, number> = {
		"anthropic:5h": Number(process.env.KONVOY_OMP_HANDOFF_AT_5H ?? "95"),
		"anthropic:7d": Number(process.env.KONVOY_OMP_HANDOFF_AT_7D ?? "99"),
	};
	const handoffOn = Object.values(handoffMarks).some(mark => mark > 0);
	const handoffMinTokens = Number(process.env.KONVOY_OMP_HANDOFF_MIN_TOKENS ?? "100000");
	// Session and window of each handoff the pane announced.
	const announced = new Set<string>();
	// The check, and handoff, under way in each session; a second one joins it.
	const handoffs = new Map<string, Promise<void>>();
	// Sessions whose latest answer was a 429: the login is at its limit, and a handoff
	// would be refused too. No window is marked, so the next answer that goes through
	// lets the session check again.
	const limited = new Set<string>();
	const noteAnswer = (ctx: ExtensionContext, message: unknown): void => {
		const outcome = answerOutcome(message);
		const session = ctx.sessionManager.getSessionId() ?? "";
		if (outcome === "limited") limited.add(session);
		else if (outcome === "served") limited.delete(session);
	};
	// The prompt cache of each session's latest answer, of those this omp process got on
	// the pane's login: a cache belongs to one login, and a chat taken up from another
	// pane, or restored, does not say which login served it.
	const caches = new Map<string, PromptCache>();
	const noteCache = (ctx: ExtensionContext, message: unknown): void => {
		const session = ctx.sessionManager.getSessionId();
		if (!session || answerOutcome(message) !== "served") return;
		// Bound ids are restricted, but the first answer after a /fresh may still come
		// from another login (see bindRequest).
		const by = field(message, "credentialId");
		const own = bound.has(session) && (typeof by !== "number" || ctx.modelRegistry.authStorage.sessions.permits(PROVIDER, session, by));
		const cache = own ? cacheOf(message, caches.get(session)) : undefined;
		if (cache) caches.set(session, cache);
		else caches.delete(session);
	};
	// Sessions omp is compacting by itself, which omp tells extensions of with a start
	// and an end: omp would refuse a handoff meanwhile, in the pane on screen.
	const compacting = new Set<string>();

	// The login's windows: from the headers of the latest answer while they are recent,
	// else from omp's usage report, waited for USAGE_WAIT_MS at most.
	const loginWindows = async (ctx: ExtensionContext, current: Login): Promise<LimitWindow[]> => {
		const seen = latestHeaders;
		if (seen && Date.now() - seen.at <= HEADERS_FRESH_MS && sameLogin(seen.login, current)) return seen.windows;
		let reports: unknown;
		try {
			// The cache entry omp's own sessions read, as in reportUsage.
			reports = await ctx.modelRegistry.authStorage.usage.reports({
				provider: PROVIDER,
				baseUrlResolver: provider => ctx.modelRegistry.getProviderBaseUrl(provider),
				signal: AbortSignal.timeout(USAGE_WAIT_MS),
			});
		} catch {
			return []; // too slow or failed: the next turn checks again
		}
		const report = loginReport(reports as Report[] | null, current);
		return report ? fromReport(reportWindows(report)) : [];
	};

	// `trigger`: the window past the mark that set off the session's check (track).
	const handOff = async (ctx: ExtensionContext, session: string, current: Login, trigger: LimitWindow | undefined): Promise<void> => {
		try {
			const due = windowPastMark(withTrigger(await loginWindows(ctx, current), trigger), handoffMarks);
			if (!due || due.exhausted) return;
			// A compaction under way: a later turn or check tries again.
			if (compacting.has(session) || (ownSession(ctx) && (manualCompactHeld || manualHandoffRuns))) return;
			const key = `${session}|${windowKey(due)}`;
			// A handoff tried, now or before, spends the session's check for the window.
			prompted.add(key);
			if (trigger) prompted.add(`${session}|${windowKey(trigger)}`);
			if (handedOff.has(key)) return;
			notice?.(due);
			if (ownSession(ctx) && !announced.has(key)) {
				announced.add(key);
				ctx.ui.notify("Konvoy: handing this chat off while its cache is warm, so it is not sent again in full later.", "info");
			}
			// In the pane omp shows a refused or failed compaction (one typed by hand) on
			// screen and resolves anyway; only onComplete says the handoff was applied.
			let applied = false;
			await ctx.compact({
				mode: "handoff",
				onComplete: () => {
					applied = true;
				},
			});
			if (applied) handedOff.add(key);
		} catch (error) {
			// omp is compacting already, or the handoff failed: the next turn tries again.
			pi.logger.warn("Konvoy: the handoff failed", { error: String(error), subagent: ctx.agent?.kind === "sub" });
		}
	};

	// The main session and its subagents alike: a vibe worker keeps a long chat of its
	// own, which the director's handoff does not shorten. With `hold`, when no run is
	// under way, omp's title stays still while the usage is checked and the chat handed
	// off, which Konvoy would take for the pane being idle; the hold keeps it working.
	// The title is the main session's; a subagent leaves it alone. `trigger` as in
	// handOff.
	const handOffIfDue = (ctx: ExtensionContext, hold: boolean, trigger?: LimitWindow): Promise<void> => {
		const session = ctx.sessionManager.getSessionId() ?? "";
		let running = handoffs.get(session);
		if (!running) {
			if (!login || !handoffOn || ctx.model?.provider !== PROVIDER || limited.has(session)) return Promise.resolve();
			if ((ctx.getContextUsage()?.tokens ?? 0) < handoffMinTokens) return Promise.resolve();
			running = handOff(ctx, session, login, trigger).finally(() => handoffs.delete(session));
			handoffs.set(session, running);
		}
		if (!hold || !ownSession(ctx)) return running;
		holdBusy(ctx);
		let held = true;
		const release = (): void => {
			if (!held) return;
			held = false;
			releaseBusy(ctx);
		};
		runEndsHold.add(release);
		return running.finally(() => {
			runEndsHold.delete(release);
			release();
		});
	};

	// The session's check for a window past the mark that shows outside its turns: the
	// director waiting for its vibe workers, the main session in a long tool call (a
	// task subagent it waits for), a subagent waiting for its background jobs, an idle
	// pane. A subagent has one only while it runs: the end of its run drops it, and its
	// next run, or a message steered into one, sets it again. Between two turns a chat
	// stays as long as it is, so one handoff tried per window does; until then (the
	// chat too short yet, the login unknown or limited, omp compacting) each window
	// past the mark that shows sets the check off again. A handoff that failed is tried
	// again after the session's next turn. A chat without a warm cache (idle too long,
	// just restored or taken up from another pane, on another model than its latest
	// answer) is left as it is: the handoff would send all of it, just when the login
	// runs low. Its next answer warms the cache, and that turn's end checks. An idle main
	// session holds omp's title; in a run omp shows the pane working anyway.
	const track = (ctx: ExtensionContext): void => {
		const session = ctx.sessionManager.getSessionId();
		if (!session) return;
		checks.set(session, due => {
			// The pane went on with another chat (/new, /resume), which has a check of its own.
			if (ctx.sessionManager.getSessionId() !== session) {
				checks.delete(session);
				return;
			}
			if (prompted.has(`${session}|${windowKey(due)}`)) return;
			if (cacheLasts(caches.get(session), ctx.model)) void handOffIfDue(ctx, ctx.isIdle(), due);
		});
	};

	// A window past the mark, or used up, in an answer of any session of the omp
	// process, or in omp's usage report: the pane tells the user, and every session
	// checks one past the mark.
	const pastMark = (windows: readonly LimitWindow[]): void => {
		const due = handoffOn ? windowPastMark(windows, handoffMarks) : undefined;
		if (!due) return;
		notice?.(due);
		if (due.exhausted) return;
		for (const check of checks.values()) check(due);
	};

	// ------------------------------------------------------------------ pauses

	// The pane is paused while any session waits; it says until the last wait ends. A
	// wait that is over stays listed until its retry has settled, and counts no more.
	const reportPause = (ctx: ExtensionContext): void => {
		const now = Date.now();
		const until = Math.max(0, ...[...pauses.values()].filter(end => end > now));
		if (until > 0) write(ctx, "Paused", "", (until / 1000).toFixed(3));
		else write(ctx, "Resumed");
	};
	const unpause = (ctx: ExtensionContext): void => {
		if (pauses.delete(ctx.sessionManager.getSessionId() ?? "")) reportPause(ctx);
	};

	// ------------------------------------------------------------------ omp events

	// A session starts, or the pane goes on with another one (/new, /resume, a branch).
	const started = (_event: unknown, ctx: ExtensionContext): void => {
		bind(ctx);
		track(ctx);
		if (!ownSession(ctx)) return;
		stopWatching(ctx);
		manualHandoffRuns = false; // the typed one hands off the chat left
		reportUsageLater(ctx);
		// The login's resets from its own report, before an answer's headers are trusted.
		void reportUsage(ctx).catch(error => pi.logger.warn("Konvoy: the usage report failed", { error: String(error) }));
		write(ctx, "SessionStart");
		// The pane's word of a window past the mark, once per window, whether or not a
		// chat is long enough for a handoff, and once more when the window is used up.
		notice = window => {
			const key = `${windowKey(window)}${window.exhausted ? "|used up" : ""}`;
			if (noticed.has(key)) return;
			noticed.add(key);
			const label = WINDOWS.find(entry => entry.id === window.id)?.label ?? window.id;
			const resets =
				window.resetsAt === undefined ? "" : `, which resets ${new Date(window.resetsAt).toLocaleString([], { weekday: "short", hour: "2-digit", minute: "2-digit" })}`;
			const used = window.exhausted ? "used up" : `used ${Math.round(window.percent)}% of`;
			ctx.ui.notify(`Konvoy: ${accountName} has ${used} its ${label} window${resets}.`, "warning");
		};
	};
	pi.on("session_start", started);
	pi.on("session_switch", started);
	pi.on("session_branch", started);
	// Before each prompt, also one steered into a run under way.
	pi.on("before_agent_start", (_event, ctx) => {
		bind(ctx);
		track(ctx);
	});
	pi.on("before_provider_request", (event, ctx) => {
		bind(ctx);
		bindRequest(ctx, event.payload);
	});
	// The login's windows as of each Claude answer, fresher than omp's usage report, in
	// any session of the omp process. omp hands extensions the answers of side requests
	// too; one served by another login (see bindRequest) is left out: by the org that
	// answered, else by its other resets, which also catch a login of the same org.
	pi.on("after_provider_response", (event, ctx) => {
		if (!login || ctx.model?.provider !== PROVIDER) return;
		const org = event.headers["anthropic-organization-id"];
		if (login.org && typeof org === "string" && lower(org) !== login.org) return;
		const parsed = headerWindows(event.headers);
		if (parsed.length === 0 || !loginResets(parsed)) return;
		const windows = withKnownResets(parsed);
		latestHeaders = { at: Date.now(), login, windows };
		reportHeaders(windows);
		pastMark(windows);
	});

	// Every run starts here: a prompt, or omp going on by itself after a background job.
	let runs = 0;
	pi.on("agent_start", (_event, ctx) => {
		track(ctx); // also a run without a prompt: a restored turn, a wake
		if (!ownSession(ctx)) return;
		releaseManualCompact(ctx);
		if (!runContinues) manualHandoffRuns = false;
		runContinues = false;
		for (const release of runEndsHold) release();
		runEndsHold.clear();
		runs++;
		stopWatching(ctx);
		write(ctx, "UserPromptSubmit");
	});

	pi.on("tool_approval_requested", (event, ctx) => {
		if (showsDialog(ctx)) write(ctx, "PermissionRequest", event.toolName);
	});
	// Konvoy shows these as a question, as it does Claude Code's.
	pi.on("tool_execution_start", (event, ctx) => {
		if (event.toolName === "ask" && showsDialog(ctx)) write(ctx, "PreToolUse", "AskUserQuestion");
	});
	pi.on("plan_review_requested", (_event, ctx) => {
		if (showsDialog(ctx)) write(ctx, "PreToolUse", "ExitPlanMode");
	});

	pi.on("input", (event, ctx) => {
		if (!ownSession(ctx)) return;
		releaseManualCompact(ctx);
		manualHandoffRuns = false;
		const typed = /^\/(compact|handoff)(?=\s|$)\s*(\S*)/.exec(event.text.trim());
		if (!typed) return;
		if (ctx.isIdle()) holdManualCompact(ctx);
		// A /compact with a handoff mode runs at once in the background; only a plain one queues.
		else if (typed[1] === "compact" && typed[2].toLowerCase() !== "handoff") manualCompactQueued = true;
		else manualHandoffRuns = true;
	});
	// At the answer, not the end of its turn, which comes only after its tool calls.
	pi.on("message_end", (event, ctx) => {
		noteCache(ctx, event.message);
	});
	// The chat goes on from another point, or from a summary: not what is cached.
	pi.on("session_tree", (_event, ctx) => {
		caches.delete(ctx.sessionManager.getSessionId() ?? "");
	});
	pi.on("session_compact", (_event, ctx) => {
		caches.delete(ctx.sessionManager.getSessionId() ?? "");
		if (!ownSession(ctx)) return;
		releaseManualCompact(ctx);
		manualHandoffRuns = false;
	});
	// Automatic compactions: at a threshold, on overflow, and while idle.
	pi.on("auto_compaction_start", (_event, ctx) => {
		compacting.add(ctx.sessionManager.getSessionId() ?? "");
		if (ownSession(ctx)) holdBusy(ctx);
	});
	pi.on("auto_compaction_end", (_event, ctx) => {
		compacting.delete(ctx.sessionManager.getSessionId() ?? "");
		if (ownSession(ctx)) releaseBusy(ctx);
	});
	// omp waits out the delay between these two; a retry that fails again starts anew.
	pi.on("auto_retry_start", (event, ctx) => {
		if (event.delayMs < PAUSE_MS) return unpause(ctx);
		pauses.set(ctx.sessionManager.getSessionId() ?? "", Date.now() + event.delayMs);
		reportPause(ctx);
	});
	pi.on("auto_retry_end", (_event, ctx) => {
		unpause(ctx);
	});

	// Each turn ends here, also in the middle of a run: one long run would otherwise go
	// from below the mark into the limit unchecked. omp writes the handoff in the
	// background and applies it between two turns, so the run goes on meanwhile; the
	// pane works anyway, so the title is left alone. Not awaited: omp awaits handlers.
	// A subagent's answer that calls no tool ends its run, and so does one that yields
	// its result (agent_end follows). omp tells extensions nothing that sets a vibe
	// worker, which gets further runs, apart from a task subagent, which is done then:
	// its handoff would be a request for nothing, and so would its check (track), which
	// its next run sets again. A yield of part of the result, after which the run goes
	// on, leaves the handoff to the next turn.
	pi.on("turn_end", (event, ctx) => {
		noteAnswer(ctx, event.message);
		if (ctx.agent?.kind === "sub") {
			const tools = toolCalls(event.message);
			if (tools.length === 0) checks.delete(ctx.sessionManager.getSessionId() ?? "");
			if (tools.length === 0 || tools.includes("yield")) return;
		}
		void handOffIfDue(ctx, false);
	});

	pi.on("agent_end", (event, ctx) => {
		// A subagent's chat is checked at its turns, and by its check (track) while its
		// run goes on or waits for its background jobs, which resume it. A run that is
		// over drops the check until the next one.
		if (ctx.agent?.kind === "sub") {
			if (event.awaitingAsyncWork) track(ctx);
			else checks.delete(ctx.sessionManager.getSessionId() ?? "");
			return;
		}
		if (!ownSession(ctx)) return;
		// Another run follows at once; only background work keeps the pane from done.
		// A session that waits for its background jobs or subagents ends no turn; its
		// check (track) runs once a window shows past the mark.
		runContinues = !!event.willContinue && !event.awaitingAsyncWork;
		if (runContinues) return;
		// The /compact typed during the run starts now.
		if (manualCompactQueued) holdManualCompact(ctx);
		const run = runs;
		// Not awaited, so omp settles the turn first. The pane reports the turn over
		// only after a handoff, which omp runs as a compaction of its own, also one the
		// last turn started.
		void (async () => {
			if (!event.awaitingAsyncWork) {
				try {
					await handOffIfDue(ctx, true);
				} catch (error) {
					pi.logger.warn("Konvoy: the handoff check failed", { error: String(error) });
				}
			}
			if (run !== runs) return; // a new run started meanwhile
			const jobs = runningJobs(ctx).join(",");
			write(ctx, "Stop", "", jobs);
			if (jobs) watchJobs(ctx, jobs);
			// A window past the mark that other panes on the login brought shows here too.
			await reportUsage(ctx)
				.then(pastMark)
				.catch(error => pi.logger.warn("Konvoy: the usage report failed", { error: String(error) }));
		})().catch(error => pi.logger.warn("Konvoy: the end of the run failed", { error: String(error) }));
	});

	pi.on("session_shutdown", (_event, ctx) => {
		unpause(ctx);
		checks.delete(ctx.sessionManager.getSessionId() ?? "");
		unbind(ctx);
		if (!ownSession(ctx)) return;
		releaseManualCompact(ctx);
		stopWatching(ctx);
		if (usageTimer) ctx.clearTimer(usageTimer);
		usageTimer = undefined;
		write(ctx, "SessionEnd");
	});
}
