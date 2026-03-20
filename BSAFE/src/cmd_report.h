#pragma once
#include "args.h"
#include "bsafe_report.h"

// Read Manager URL and API key from HKLM (machine-level config).
bool read_machine_server_config(Report::ServerConfig& out);

// bsafe report [--repo <path>] [--count N] [--telemetry]
// Shows recent operation reports from repo/reports/.
int cmd_report(const Args& args);

// bsafe set-server [--repo <path>] --server-url <url> --api-key <key>
// With --repo, configures dashboard server URL and API key in bsafe.bst.
// Without --repo, stores machine-level config in HKLM\SOFTWARE\BSAFE\Config.
int cmd_set_server(const Args& args);

// bsafe unset-server [--repo <path>]
// Removes dashboard server configuration (repo-level or machine-level) and unregisters the agent.
int cmd_unset_server(const Args& args);

// bsafe poll-server [--repo <path>]
// Polls the dashboard server for pending remote commands and executes them.
// Without --repo, machine-level config is used and only license-* commands are executed.
// Designed to be run by Task Scheduler or called after each operation.
int cmd_poll_server(const Args& args);

// report-email-get: read report email/SMTP config from HKLM (machine-level).
// report-email-set: write config (--report-email-to, --report-smtp-host, etc.).
// report-email-clear: remove report email config.
// report-email-test: send a test email using current registry settings (for validation).
int cmd_report_email_get(const Args& args);
int cmd_report_email_set(const Args& args);
int cmd_report_email_clear(const Args& args);
int cmd_report_email_test(const Args& args);

// Scheduler catch-up grace minutes in HKLM\SOFTWARE\BSAFE\Config\SchedulerCatchupMinutes.
int cmd_scheduler_catchup_get(const Args& args);
int cmd_scheduler_catchup_set(const Args& args);
