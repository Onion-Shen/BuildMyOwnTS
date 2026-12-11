function fail(): number {
  throw new Error("boom");
}

console.log("before");
fail();
console.log("after");
