// IDHANQuickJSTester --runs 5 test.js
export default async function run(index) {
    console.log(`run ${index}: started`);

    const seconds = await sleepRandom();

    console.log(`run ${index}: resumed after ${seconds}s`);
}
