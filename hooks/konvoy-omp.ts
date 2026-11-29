/**
 * Konvoy's extension for omp. Konvoy adds `--extension <this file>` to an omp pane's
 * command. Outside a Konvoy pane (KONVOY_PANE unset), or when Konvoy is gone, it does
 * nothing. It does three things:
 *
 * 1. Events. It tells Konvoy what the session is doing, as Konvoy's hook does for
 *    Claude Code; omp runs no Claude Code hooks. It appends one line per event to the
 *    pane's event file, in the hook's format:
 *      time  event  session_id  tool_name  notification_type  config_dir  background_tasks
 *    omp's title tells Konvoy whether omp works. These events say which chat runs (for
 *    restart and restore), what a dialog waits for, and when the turn and the
 *    background jobs it left are over.
 *
 * 2. Binding. The session may only use the Claude login of the pane's account
 *    (KONVOY_ACCOUNT_DIR), as a Claude Code pane does: omp's ranking never moves it to
 *    another login, not even when this one hits its limit. omp may still spend a saved
 *    reset on this login, as its claudeResets settings allow.
 *
 * 3. Handoff. A prompt cache belongs to one login and lasts at most an hour, so a long
 *    chat that waits out a limit, or moves to another account, is sent again in full.
 *    Once the login has used KONVOY_OMP_HANDOFF_AT percent of its 5 hour or 7 day
 *    window and the chat holds at least KONVOY_OMP_HANDOFF_MIN_TOKENS tokens, the
 *    extension runs omp's handoff compaction after the turn, while the login still
 *    serves and its cache is warm. What is sent again later is the handoff document
 *    and the latest messages.
 */
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import type { ExtensionAPI, ExtensionContext } from "@oh-my-pi/pi-coding-agent";

// Claude Code's names for the kinds of background tasks, which Konvoy shows.
const JOB_KINDS: Record<string, string> = { bash: "shell", task: "subagent" };

// A list of background jobs that turns empty must stay empty this long before the pane
// counts as done: a finished job often resumes the session right away.
const QUIET_MS = 4000;
const POLL_MS = 2000;

// omp's provider id for Claude, and the windows of a Claude login that block it.
const PROVIDER = "anthropic";
const WINDOW_LIMITS = ["anthropic:5h", "anthropic:7d"];

const lower = (value: unknown): string => (typeof value === "string" ? value.trim().toLowerCase() : "");

export interface Login {
	email: string;
	org: string;
	accountId: string;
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
	limits: { id: string; amount: Amount; window?: { label?: string; resetsAt?: number } }[];
}

// A login's usage report, matched as omp matches them: the org, then the account id,
// else the email.
export function loginReport<R extends Report>(reports: readonly R[] | null | undefined, login: Login): R | undefined {
	return reports?.find(report => {
		const meta = report.metadata ?? {};
		if (report.provider !== PROVIDER || lower(meta.orgId) !== login.org) return false;
		const accountId = lower(meta.accountId);
		return login.accountId && accountId ? accountId === login.accountId : lower(meta.email) === login.email;
	});
}

// The 5 hour or 7 day window of a report once `mark` percent of it is used, with a key
// that changes when the window resets.
export function windowPastMark(report: Report | undefined, mark: number): { key: string; label: string; percent: number } | undefined {
	for (const limit of report?.limits ?? []) {
		if (!WINDOW_LIMITS.includes(limit.id)) continue;
		const used = usedFraction(limit.amount);
		if (used !== undefined && used * 100 >= mark) {
			return { key: `${limit.id}|${limit.window?.resetsAt ?? ""}`, label: limit.window?.label ?? limit.id, percent: Math.round(used * 100) };
		}
	}
	return undefined;
}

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
		const line = [time, event, resumableId(ctx), tool, "", "", tasks].join("\t");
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
	let timer: ReturnType<typeof setInterval> | undefined;
	const stopWatching = (): void => {
		if (timer) clearInterval(timer);
		timer = undefined;
	};
	const watchJobs = (ctx: ExtensionContext, reported: string): void => {
		stopWatching();
		let emptySince = 0;
		timer = setInterval(() => {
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
				stopWatching();
				write(ctx, "Stop");
			}
		}, POLL_MS);
		timer.unref?.();
	};

	// ------------------------------------------------------------------ binding

	const accountName = process.env.KONVOY_ACCOUNT_NAME || "this pane's account";
	const accountDir = process.env.KONVOY_ACCOUNT_DIR;
	const login = accountDir ? accountLogin(accountDir) : undefined;
	const bound = new Set<string>();
	let warned = false;
	const warnOnce = (ctx: ExtensionContext, message: string): void => {
		if (warned || !ctx.hasUI) return;
		warned = true;
		ctx.ui.notify(`Konvoy: ${message}`, "warning");
	};

	// omp's identity key for the login, email:<address>|org:<id>, taken from the stored
	// login so it matches exactly. Without one the session can use no Claude login.
	const identityKey = (ctx: ExtensionContext, found: Login): string => {
		const stored = ctx.modelRegistry.authStorage.credentials
			.list(PROVIDER)
			.find(
				row =>
					row.credential.type === "oauth" &&
					lower(row.credential.email) === found.email &&
					lower(row.credential.orgId) === found.org,
			);
		if (!stored) warnOnce(ctx, `omp has no login for ${accountName}. Log in to it with /login, or this pane cannot reach Claude.`);
		const org = stored?.credential.type === "oauth" ? stored.credential.orgId?.trim() : undefined;
		return `email:${found.email}|org:${org || found.org}`;
	};

	// Each session restricts itself once, before its first request: the main session
	// when it starts or switches, a subagent (which inherits no restriction) when its
	// first run or request begins. Side requests use the main session's id.
	const bind = (ctx: ExtensionContext): void => {
		if (!accountDir) return;
		if (!login) {
			warnOnce(ctx, `no Claude login found for ${accountName} in ${accountDir}; this omp pane may use any login.`);
			return;
		}
		const id = ctx.sessionManager.getSessionId();
		if (!id || bound.has(id)) return;
		try {
			ctx.modelRegistry.authStorage.sessions.restrict(PROVIDER, id, [identityKey(ctx, login)]);
			bound.add(id);
		} catch (error) {
			pi.logger.warn("Konvoy: binding the session to its login failed", { error: String(error) });
		}
	};

	// ------------------------------------------------------------------ handoff

	const handoffAt = Number(process.env.KONVOY_OMP_HANDOFF_AT ?? "90");
	const handoffMinTokens = Number(process.env.KONVOY_OMP_HANDOFF_MIN_TOKENS ?? "100000");
	// Session and window (with its reset time) of each handoff: one per window.
	const handedOff = new Set<string>();

	const handOffIfDue = async (ctx: ExtensionContext): Promise<void> => {
		if (!login || !(handoffAt > 0) || ctx.model?.provider !== PROVIDER) return;
		if ((ctx.getContextUsage()?.tokens ?? 0) < handoffMinTokens) return;
		// omp's title stays still while the usage is checked and during a compaction,
		// which Konvoy would take for the turn being over. Its static working form keeps
		// the pane busy until the end.
		ctx.ui.setTitle(`π : ${ctx.sessionManager.getSessionName() || path.basename(ctx.cwd)}`);
		try {
			const reports = await ctx.modelRegistry.authStorage.usage.reports({ provider: PROVIDER });
			const window = windowPastMark(loginReport(reports as Report[] | null, login), handoffAt);
			if (!window) return;
			const key = `${ctx.sessionManager.getSessionId()}|${window.key}`;
			if (handedOff.has(key)) return;
			handedOff.add(key);
			ctx.ui.notify(
				`Konvoy: ${accountName} has used ${window.percent}% of its ${window.label} window. Handing this chat off while its cache is warm, so it is not sent again in full later.`,
				"info",
			);
			await ctx.compact({ mode: "handoff" });
		} finally {
			ctx.ui.setTitle(""); // gives the title back to omp
		}
	};

	// ------------------------------------------------------------------ omp events

	// A session starts, or the pane goes on with another one (/new, /resume, a branch).
	const started = (_event: unknown, ctx: ExtensionContext): void => {
		bind(ctx);
		if (!ownSession(ctx)) return;
		stopWatching();
		write(ctx, "SessionStart");
	};
	pi.on("session_start", started);
	pi.on("session_switch", started);
	pi.on("session_branch", started);
	pi.on("before_agent_start", (_event, ctx) => {
		bind(ctx);
	});
	pi.on("before_provider_request", (_event, ctx) => {
		bind(ctx);
	});

	// Every run starts here: a prompt, or omp going on by itself after a background job.
	let runs = 0;
	pi.on("agent_start", (_event, ctx) => {
		if (!ownSession(ctx)) return;
		runs++;
		stopWatching();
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

	pi.on("agent_end", (event, ctx) => {
		if (!ownSession(ctx)) return;
		// Another run follows at once; only background work keeps the pane from done.
		if (event.willContinue && !event.awaitingAsyncWork) return;
		const run = runs;
		// Not awaited, so omp settles the turn first. The pane reports the turn over
		// only after a handoff, which omp runs as a compaction of its own.
		void (async () => {
			if (!event.awaitingAsyncWork) {
				try {
					await handOffIfDue(ctx);
				} catch (error) {
					pi.logger.warn("Konvoy: the handoff failed", { error: String(error) });
				}
			}
			if (run !== runs) return; // a new run started meanwhile
			const jobs = runningJobs(ctx).join(",");
			write(ctx, "Stop", "", jobs);
			if (jobs) watchJobs(ctx, jobs);
		})();
	});

	pi.on("session_shutdown", (_event, ctx) => {
		if (!ownSession(ctx)) return;
		stopWatching();
		write(ctx, "SessionEnd");
	});
}
