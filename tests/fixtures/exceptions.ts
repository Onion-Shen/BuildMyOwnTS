// M7：try/catch/finally、运行期 TDZ 与错误对象。
const log = [];

function risky(value) {
  if (value < 0) {
    throw new RangeError("negative");
  }
  return value * 2;
}

try {
  risky(-1);
} catch (error) {
  log.push(error.name);
  log.push(error.message);
}

try {
  log.push("try");
} finally {
  log.push("finally");
}

function cleanup() {
  try {
    return "result";
  } finally {
    log.push("cleanup");
  }
}

const returned = cleanup();

let afterLookup = "";
try {
  afterLookup = later;
} catch (error) {
  afterLookup = error.name;
}
let later = 1;

console.log(log.join("|") + ":" + returned + ":" + afterLookup);
