const demo = require("./lib/cjs.cjs");

console.log(demo.base, demo.bump(5), demo.ignored === undefined);
