/**
 * Konvoy's extension for omp. Konvoy adds `--extension <this file>` to an omp pane's
 * command. Outside a Konvoy pane (KONVOY_PANE unset), or when Konvoy is gone, it does
 * nothing. It does four things:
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
 *    reach no Claude login until it is there (a /login in the pane).
 *
 * 3. Handoff. A prompt cache belongs to one login and lasts at most an hour, so a long
 *    chat that waits out a limit, or moves to another account, is sent again in full.
 *    Once the login has used KONVOY_OMP_HANDOFF_AT percent of its 5 hour or 7 day
 *    window and the chat holds at least KONVOY_OMP_HANDOFF_MIN_TOKENS tokens, the
 *    extension runs omp's handoff compaction after the turn, while the login still
 *    serves and its cache is warm. What is sent again later is the handoff document
 *    and the latest messages.
 *
 * 4. Usage. After each turn and every 5 minutes it writes the login's 5 hour and 7 day
 *    windows and saved resets as the pane's report for Konvoy's usage helper, as
 *    konvoy-statusline does for Claude Code, under the account's key
 *    (KONVOY_ACCOUNT_KEY). The numbers are the ones omp has: its usage reports are
 *    cached per login for 5 minutes, shared by all omp processes, and the extension
 *    never asks for fresh ones, so omp fetches no more often than its status line
 *    already makes it. The report says when omp fetched them, so the helper ranks it
 *    against a Claude Code pane's by that time, not by when the file was written.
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
const USAGE_EVERY_MS = 5 * 60_000;
// How long the end of a turn waits for omp's usage numbers before it skips the handoff
// check. They are usually cached; a fetch that hangs must not keep the pane working.
const USAGE_WAIT_MS = 5000;

// omp's provider id for Claude, and the windows of a Claude login that block it.
const PROVIDER = "anthropic";
const WINDOW_LIMITS = ["anthropic:5h", "anthropic:7d"];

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
	limits: { id: string; amount: Amount; window?: { label?: string; resetsAt?: number } }[];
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

// One window of a report as Konvoy's usage helper takes it: percent used, and the reset
// in epoch seconds.
export function windowFigures(report: Report, id: string): { percent: number; resets_at: number | null } | null {
	const limit = report.limits.find(entry => entry.id === id);
	const used = usedFraction(limit?.amount);
	if (used === undefined) return null;
	const resetsAt = limit?.window?.resetsAt;
	return { percent: Math.round(used * 1000) / 10, resets_at: typeof resetsAt === "number" ? Math.round(resetsAt / 1000) : null };
}

// The login's saved resets: how many it has banked, and when the first of them expires,
// as omp's usage display counts them.
export function savedResets(report: Report, now = Date.now()): { available: number; expires_at: number | null } | undefined {
	const credits = report.resetCredits;
	if (typeof credits?.availableCount !== "number") return undefined;
	let soonest: number | undefined;
	for (const credit of credits.credits ?? []) {
		if (!credit.expiresAt || credit.remainingCount === 0 || credit.status === "redeemed") continue;
		const at = Date.parse(credit.expiresAt);
		if (Number.isFinite(at) && at > now && (soonest === undefined || at < soonest)) soonest = at;
	}
	return { available: Math.max(0, Math.trunc(credits.availableCount)), expires_at: soonest === undefined ? null : Math.round(soonest / 1000) };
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
		if (matches.size !== 1) {
			warnOnce(
				ctx,
				"missing",
				matches.size === 0
					? `omp has no login for ${accountName}. Log in to it with /login, or this pane cannot reach Claude.`
					: `the OmpLogin of ${accountName} is an email with several organizations in omp. Add |org:<id> to it (konvoy --omp-logins prints the lines); until then this pane can reach no Claude login.`,
			);
			return undefined;
		}
		const [[key, match]] = matches;
		return {
			key,
			login: { email: match.login.email, org: match.login.org || wanted.org, accountId: wanted.accountId || match.accountId },
		};
	};

	// Each session restricts itself before its first request: the main session when it
	// starts or switches, a subagent (which inherits no restriction) when its first run
	// or request begins. Side requests use the main session's id. A login that cannot be
	// found leaves the session no Claude login, and is looked for again at its next run
	// or request, so a /login in the pane takes effect without a restart.
	const bind = (ctx: ExtensionContext): void => {
		if (!fromKonvoy) return;
		if (ompLoginIgnored) {
			warnOnce(ctx, "ignored", `the OmpLogin of ${accountName} differs from its Claude login and is ignored: this pane uses the Claude login.`);
		}
		const id = ctx.sessionManager.getSessionId();
		if (!id || bound.has(id)) return;
		let found: { key: string; login: Login } | undefined;
		try {
			found = resolve(ctx);
		} catch (error) {
			pi.logger.warn("Konvoy: looking up the session's login failed", { error: String(error) });
		}
		try {
			ctx.modelRegistry.authStorage.sessions.restrict(PROVIDER, id, found ? [found.key] : []);
			if (found) {
				login = found.login;
				bound.add(id);
			}
		} catch (error) {
			pi.logger.warn("Konvoy: binding the session to its login failed", { error: String(error) });
		}
	};

	// ------------------------------------------------------------------ usage

	const accountKey = process.env.KONVOY_ACCOUNT_KEY;
	const reportDir = path.join(runtime, "konvoy", "statusline");
	const reportFile = path.join(reportDir, `${pane}.json`);
	// The session to ask; the latest of the pane's own.
	let usageCtx: ExtensionContext | undefined;
	let usageTimer: ReturnType<typeof setInterval> | undefined;

	// Written only when the numbers changed, and only while the pane is open: Konvoy
	// removes the event file and the report when it closes the pane, so a report that
	// comes in after that is dropped. "as_of" is when omp fetched the numbers, which
	// may be minutes before this report.
	const paneOpen = (): boolean => fs.existsSync(file) && fs.existsSync(reportDir);
	const reportUsage = async (ctx: ExtensionContext): Promise<void> => {
		if (!accountKey || !login || !paneOpen()) return;
		const reports = await ctx.modelRegistry.authStorage.usage.reports({ provider: PROVIDER });
		const report = loginReport(reports as (Report & { fetchedAt?: number })[] | null, login);
		if (!report || !paneOpen()) return;
		const doc = {
			account: accountKey,
			as_of: typeof report.fetchedAt === "number" ? Math.round(report.fetchedAt / 100) / 10 : undefined,
			five_hour: windowFigures(report, "anthropic:5h"),
			seven_day: windowFigures(report, "anthropic:7d"),
			resets: savedResets(report),
		};
		if (!doc.five_hour && !doc.seven_day) return;
		const text = JSON.stringify(doc);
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
		usageTimer = setInterval(() => {
			if (usageCtx) void reportUsage(usageCtx).catch(() => {});
		}, USAGE_EVERY_MS);
		usageTimer.unref?.();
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
	// A /compact typed by hand. omp tells extensions only of its success, so a failed
	// one holds until the next input or run.
	let manualCompactHeld = false;
	const releaseManualCompact = (ctx: ExtensionContext): void => {
		if (!manualCompactHeld) return;
		manualCompactHeld = false;
		releaseBusy(ctx);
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
		// the pane busy until the end. The check waits USAGE_WAIT_MS at most.
		ctx.ui.setTitle(`π : ${ctx.sessionManager.getSessionName() || path.basename(ctx.cwd)}`);
		try {
			let reports: unknown;
			try {
				reports = await ctx.modelRegistry.authStorage.usage.reports({ provider: PROVIDER, signal: AbortSignal.timeout(USAGE_WAIT_MS) });
			} catch {
				return; // too slow or failed: the next turn checks again
			}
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
		reportUsageLater(ctx);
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
		releaseManualCompact(ctx);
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

	pi.on("input", (event, ctx) => {
		if (!ownSession(ctx)) return;
		releaseManualCompact(ctx);
		if (/^\/compact(\s|$)/.test(event.text.trim())) {
			manualCompactHeld = true;
			holdBusy(ctx);
		}
	});
	pi.on("session_compact", (_event, ctx) => {
		if (ownSession(ctx)) releaseManualCompact(ctx);
	});
	// Automatic compactions: at a threshold, on overflow, and while idle.
	pi.on("auto_compaction_start", (_event, ctx) => {
		if (ownSession(ctx)) holdBusy(ctx);
	});
	pi.on("auto_compaction_end", (_event, ctx) => {
		if (ownSession(ctx)) releaseBusy(ctx);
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
			await reportUsage(ctx).catch(error => pi.logger.warn("Konvoy: the usage report failed", { error: String(error) }));
		})();
	});

	pi.on("session_shutdown", (_event, ctx) => {
		if (!ownSession(ctx)) return;
		releaseManualCompact(ctx);
		stopWatching();
		if (usageTimer) clearInterval(usageTimer);
		usageTimer = undefined;
		write(ctx, "SessionEnd");
	});
}
