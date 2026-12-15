-- SPDX-License-Identifier: MIT
--
-- fyai actions for Rex: open the fleet overview (`fyai fleet top`) beside the
-- focused terminal, and jump to the next session that waits on a question.
--
-- Load it from the Rex configuration file (~/.config/rex/init.lua):
--
--   package.path = "/path/to/fyai/contrib/rex/?.lua;" .. package.path
--   require("fyai").setup{
--     keys = { top = "shift+cmd+f", next = "shift+cmd+j" },
--   }
--
-- then `rex config reload`. See README.md beside this file.
--
-- fyai keeps the fleet: workers, questions and history. Rex keeps the
-- blocks. The overview opens and closes the panes itself (`--host rex`), so
-- these actions only start it and send it keys; they never type into a
-- worker and never answer a question.

local M = {
	-- The program, as the shell of a new terminal finds it.
	program = "fyai",
	-- The label of the block of the overview, how the actions find it.
	label = "fyai-top",
}

local shell = "com.superlogical.terminal.shell"

-- The block of the overview, or nil.
local function top_block()
	local b = rex.block(M.label)
	return b
end

-- The command of the overview; the terminal starts it in a fyai project.
local function top_command()
	return { M.program, "fleet", "top", "--host", "rex" }
end

-- Open the overview beside @block_id, or focus it when it runs.
local function open_top(ctx, args)
	local b = top_block()
	if b ~= nil then
		rex.session.focus_block{ block_id = b }
		return { block_id = b.id, opened = false }
	end
	local split, err = rex.session.new_split{
		block_id  = ctx.block_id,
		direction = "horizontal",
		side      = "before",
		focus     = true,
		layout    = rex.layout.block{
			flavor  = shell,
			options = {
				command = top_command(),
				cwd     = args.dir,
				exit    = { on_completion = false },
			},
		},
	}
	if err ~= nil then error(err, 0) end
	local id = split.block_ids[1]
	rex.session.set_block_label{ block_id = id, label = M.label }
	return { block_id = id, opened = true }
end

-- Ask the overview for the next session that waits: it selects it and, with
-- a pane open for it, gives that pane the keys.
local function next_question(ctx, args)
	local b = top_block()
	if b == nil then
		error("no fyai overview: run the action fyai_top first", 0)
	end
	local ok, err = b:write{ data = "n" }
	if ok == nil then error(err, 0) end
	return { block_id = b.id }
end

function M.setup(opts)
	opts = opts or {}
	M.program = opts.program or M.program
	M.label = opts.label or M.label
	rex.action{
		name        = "fyai_top",
		title       = "fyai: Fleet Overview",
		description = "Open `fyai fleet top` beside the focused terminal, " ..
			      "or focus it when it runs.",
		category    = "fyai",
		keywords    = { "fleet", "agents", "top" },
		args        = { dir = "string?" },
		run         = open_top,
	}
	rex.action{
		name        = "fyai_next_question",
		title       = "fyai: Next Question",
		description = "Select the next fyai session that waits on a question.",
		category    = "fyai",
		keywords    = { "fleet", "question", "waiting" },
		run         = next_question,
	}
	local keys = opts.keys or {}
	if keys.top then rex.bind(keys.top, "fyai_top") end
	if keys.next then rex.bind(keys.next, "fyai_next_question") end
	return M
end

return M
