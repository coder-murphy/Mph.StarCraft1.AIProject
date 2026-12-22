import { useEffect, useState } from 'react';
import { Check, Copy, RefreshCw } from 'lucide-react';
import type { Plan } from '../model/types';

interface JsonPaneProps {
  plan: Plan;
  onApply: (next: Plan) => void;
}

export function JsonPane({ plan, onApply }: JsonPaneProps) {
  const formatted = JSON.stringify(plan, null, 2);
  const [draft, setDraft] = useState(formatted);
  const [parseError, setParseError] = useState<string | null>(null);
  const [copied, setCopied] = useState(false);

  useEffect(() => {
    setDraft(formatted);
    setParseError(null);
  }, [formatted]);

  const handleApply = () => {
    try {
      const parsed = JSON.parse(draft) as Plan;
      if (!parsed || typeof parsed !== 'object' || !parsed.meta || !parsed.profile) {
        setParseError('JSON 必须包含 meta / profile / decision / production');
        return;
      }
      setParseError(null);
      onApply(parsed);
    } catch (e) {
      setParseError(e instanceof Error ? e.message : 'JSON 解析失败');
    }
  };

  const handleCopy = async () => {
    await navigator.clipboard.writeText(draft);
    setCopied(true);
    setTimeout(() => setCopied(false), 1500);
  };

  const dirty = draft !== formatted;

  return (
    <div className="json-pane">
      <div className="json-pane-bar">
        <span className="json-pane-title">Plan JSON 源码（与积木树双向同步）</span>
        <div className="json-pane-actions">
          <button type="button" className="btn-secondary btn-sm" onClick={handleCopy}>
            {copied ? <Check size={13} /> : <Copy size={13} />}
            <span>{copied ? '已复制' : '复制 JSON'}</span>
          </button>
          {dirty && (
            <>
              <button
                type="button"
                className="btn-secondary btn-sm"
                onClick={() => {
                  setDraft(formatted);
                  setParseError(null);
                }}
              >
                <RefreshCw size={13} /> 还原
              </button>
              <button type="button" className="btn-primary btn-sm" onClick={handleApply}>
                应用源码改动
              </button>
            </>
          )}
        </div>
      </div>
      {parseError && <div className="json-error-bar">解析错误：{parseError}</div>}
      <textarea
        className="json-textarea"
        spellCheck={false}
        value={draft}
        onChange={(e) => setDraft(e.target.value)}
      />
    </div>
  );
}
