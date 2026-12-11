const base = 10;

module.exports = {
  base,
  bump(value) {
    return value + base;
  },
};

exports.ignored = "stale";
console.log("cjs ran", typeof module, __dirname.length > 0);
