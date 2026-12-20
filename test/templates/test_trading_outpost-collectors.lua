include "test/scripting/lunit.lua"
include "test/scripting/check_game_end.lua"

winner = 1

run(function()
  p = game.players[winner]
  -- With custom starting positions, the AI builds the HQ only after it has picked its
  -- position, which can take a while on a slow machine
  local waited = 0
  b = p:get_buildings(p.tribe.name .. "_headquarters")
  while #b == 0 and waited < 120000 do
    sleep(1000)
    waited = waited + 1000
    b = p:get_buildings(p.tribe.name .. "_headquarters")
  end
  print("Adding some gold to the winner's HQ")
  assert_not_equal(0, #b, "## No HQ found ##")
  b[1]:set_wares("gold", 1000)
  -- Time limited win condition, let's just wait.
end)

check_win_condition(winner)
