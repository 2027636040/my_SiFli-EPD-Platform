export function tokenize(text) {
  const tokens = [];
  for (const match of text.toLowerCase().matchAll(/[\p{Script=Han}]+|[\p{L}\p{N}_]+/gu)) {
    const value = match[0];
    if (/\p{Script=Han}/u.test(value)) {
      const characters = Array.from(value);
      if (characters.length === 1) {
        tokens.push(characters[0]);
      } else {
        for (let i = 0; i + 1 < characters.length; i++) tokens.push(characters[i] + characters[i + 1]);
      }
    } else if (value.includes('_')) {
      const parts = value.split('_').filter(Boolean);
      for (const part of parts) tokens.push(part);
      for (let i = 0; i + 1 < parts.length; i++) tokens.push(`${parts[i]}_${parts[i + 1]}`);
    } else {
      tokens.push(value);
    }
  }
  return tokens;
}
