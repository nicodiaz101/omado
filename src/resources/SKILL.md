---
name: omado
description: Manage OmaDo v3 tasks, My Day, timeline events, reminders, and LAN P2P mesh sync via the official local MCP server (`omado mcp`).
---

# OmaDo v3 Skill

Use the **`omado` MCP server** (`omado mcp`) for all task, reminder, timeline, and mesh status operations.

## Golden Rule

- **NEVER** run `sqlite3` directly against `omado.db` or modify OmaDo database files by hand. Direct SQL bypasses Hybrid Logical Clock (HLC) stamping, `local_seq`, soft-delete tombstones, D-Bus refresh signals, and LAN P2P mesh replication.

## Available MCP Tools

- `omado_get_my_day` — Today's tasks, overdue tasks, read-only calendar events, and cached weather.
- `omado_get_timeline` — Scheduled tasks and calendar events for the next `N` days.
- `omado_list_task_lists` — Lists with pending counts.
- `omado_search_tasks` — Search tasks by title/body.
- `omado_create_task` — Create task with optional steps, `dueAt`, `dueHasTime`, `recurrence`, and `reminders`.
- `omado_update_task` — Update task fields safely with HLC + `local_seq`.
- `omado_complete_task` — Toggle task completion.
- `omado_snooze_task` — Update only `snoozed_until` without changing `due_at`.
- `omado_delete_task` — Soft-delete with tombstone cascade.
- `omado_manage_steps` — `list | add | toggle | delete` subtasks.
- `omado_manage_reminders` — `list | add | delete` child reminders.
- `omado_reschedule_overdue` — Reschedule one or all overdue tasks for My Day.
- `omado_get_mesh_status` — Non-secret P2P mesh status (never exposes keys).
- `omado_trigger_mesh_sync` — Request an immediate LAN mesh sync.
