import json
with open(r'C:\Users\João\.gemini\antigravity\brain\159754c0-2445-40c2-9c72-90f453cc203d\.system_generated\logs\transcript_full.jsonl', 'r', encoding='utf-8', errors='ignore') as f:
    lines = f.readlines()
obj = json.loads(lines[6713])
print(obj.get('content'))
