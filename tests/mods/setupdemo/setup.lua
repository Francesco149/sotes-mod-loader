-- setupdemo — tests/boot.sh: a first-time setup slow enough to look at.
for i = 1, 40 do
  mod.setup.progress(i / 40, ("converting sheet %d of 40"):format(i))
  local t = os.clock(); while os.clock() - t < 0.05 do end
end
assert(mod.fs.write(mod.fs.join(mod.data_dir, "done.txt"), "ok\n"))
