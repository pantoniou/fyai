-- SPDX-License-Identifier: MIT
--
-- Keep the label of the overview block saying how many sessions of the
-- fleet wait on a question, from the events of `fyai fleet watch`.
--
--   rex do contrib/rex/fleet-label.lua dir=/path/to/root
--
-- Arguments:
--   dir      the root of the fleet, or a project in it (required)
--   program  the fyai program (default: fyai)
--   block    the block to label (default: the block labelled fyai-top)
--
-- It runs until the stream ends or Ctrl-C. It reads state only: it answers
-- nothing and types into no terminal.

local dir = rex.args.dir
if dir == nil then error("name the fleet: dir=/path/to/root", 0) end
local target = rex.block(rex.args.block or "fyai-top")
if target == nil then error("no block to label: open the overview first", 0) end

-- The sessions that wait, by name, with the id of their question.
local waiting = {}
local partial = ""

local function relabel()
	local n = 0
	for _ in pairs(waiting) do n = n + 1 end
	local label = n == 0 and "fyai-top" or string.format("fyai-top (%d waiting)", n)
	rex.session.set_block_label{ block_id = target, label = label }
end

local function event(ev)
	if ev.event == "snapshot" then
		waiting = {}
		for _, s in ipairs(ev.sessions or {}) do
			if s.question ~= nil then
				waiting[s.project .. ":" .. s.branch] = s.question.id
			end
		end
	elseif ev.event == "question.opened" then
		waiting[ev.name] = ev.question.id
	elseif ev.event == "question.closed" or ev.event == "member.removed" then
		waiting[ev.name] = nil
	else
		return
	end
	relabel()
end

-- The events come as JSON lines, in pieces of any size.
local function output(data)
	partial = partial .. data
	while true do
		local nl = partial:find("\n", 1, true)
		if nl == nil then break end
		local line = partial:sub(1, nl - 1)
		partial = partial:sub(nl + 1)
		if line ~= "" then
			local ok, ev = pcall(rex.json.decode, line)
			if ok and type(ev) == "table" then event(ev) end
		end
	end
end

local h, err = rex.exec.start(
	{ rex.args.program or "fyai", "fleet", "watch", "--output", "json" },
	{ cwd = dir, stdout = output })
if h == nil then error(err, 0) end
local r = h:wait()
return { code = r and r.code }
