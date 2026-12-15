-- SPDX-License-Identifier: MIT
--
-- Open a window for a fyai fleet: the overview fills it, and the panes that
-- it opens split it beside the overview.
--
--   rex do contrib/rex/fleet-window.lua dir=/path/to/root
--
-- Arguments:
--   dir      the root of the fleet, or a project in it (required)
--   program  the fyai program (default: fyai, as the shell finds it)
--   panes    the most panes that the overview opens by itself (default 4)

local dir = rex.args.dir
if dir == nil then error("name the fleet: dir=/path/to/root", 0) end

local command = { rex.args.program or "fyai", "fleet", "top", "--host", "rex" }
if rex.args.panes ~= nil then
	table.insert(command, "--max-panes")
	table.insert(command, tostring(rex.args.panes))
end

local w, err = rex.session.new_window{
	layout = rex.layout.block{
		flavor  = "com.superlogical.terminal.shell",
		options = {
			command = command,
			cwd     = dir,
			exit    = { on_completion = false },
		},
	},
}
if err ~= nil then error(err, 0) end
rex.session.set_window_label{ window_id = w.window_id, label = "fyai fleet" }
if w.block_ids ~= nil and w.block_ids[1] ~= nil then
	-- The label by which the actions of fyai.lua find the overview.
	rex.session.set_block_label{ block_id = w.block_ids[1], label = "fyai-top" }
end
return { window_id = w.window_id }
