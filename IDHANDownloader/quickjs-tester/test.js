console.log('TEST!');


const url = new URL("https://example.com");
url.searchParams = new URLSearchParams();

const response = await fetch("https://example.com");

if (!response.ok) {
    throw new Error('Fuck');
}

const html = await response.text();

console.log(html);













