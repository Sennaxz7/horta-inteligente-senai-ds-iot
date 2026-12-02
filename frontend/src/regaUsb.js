export async function regarPorUsb(dispositivoId, zonaId) {
  if (!navigator.serial) {
    throw new Error('Abra o frontend no Chrome ou Edge para desktop, via localhost ou HTTPS.');
  }
  const port = await navigator.serial.requestPort().catch(error => {
    if (error.name === 'NotFoundError') throw new Error('Nenhuma porta USB selecionada.');
    throw error;
  });
  try {
    await port.open({ baudRate: 115200 });
  } catch {
    throw new Error('Não foi possível abrir a porta. Feche o Monitor Serial da Arduino IDE e confira a conexão USB.');
  }

  const reader = port.readable.getReader();
  const decoder = new TextDecoder();
  let buffer = '';
  let enviado = false;
  // Limita a espera sem reenviar um comando que já pode ter sido executado.
  const timeout = setTimeout(() => { reader.cancel().catch(() => {}); }, 20000);
  async function enviar(comando) {
    const writer = port.writable.getWriter();
    try {
      await writer.write(new TextEncoder().encode(comando));
    } finally {
      writer.releaseLock();
    }
  }
  try {
    await enviar('?');
    let iniciou = false;
    for (;;) {
      const { value, done } = await reader.read();
      if (done) break;
      buffer += decoder.decode(value, { stream: true });
      const linhas = buffer.split('\n');
      buffer = linhas.pop().slice(-2048);
      for (const trecho of linhas) {
        const linha = trecho.trim();
        if (!enviado && linha.startsWith('HORTA_USB ')) {
          if (linha !== `HORTA_USB ${dispositivoId} ${zonaId}`) {
            throw new Error('O ESP32 selecionado não corresponde à zona vinculada à planta.');
          }
          enviado = true;
          await enviar('w');
        } else if (enviado && linha === 'HORTA_REGA INICIADA') {
          iniciou = true;
        } else if (enviado && linha.startsWith('HORTA_REGA BLOQUEADA ')) {
          throw new Error(linha.slice('HORTA_REGA BLOQUEADA '.length));
        } else if (iniciou && linha === 'HORTA_REGA CONCLUIDA') {
          return;
        } else if (iniciou && linha.startsWith('HORTA_REGA FALHA ')) {
          throw new Error('Rega interrompida: ' + linha.slice('HORTA_REGA FALHA '.length));
        }
      }
    }
    throw new Error(enviado
      ? 'O ESP32 não confirmou o resultado. Confira o histórico antes de tentar de novo.'
      : 'O ESP32 não respondeu. Confira a porta selecionada e grave o firmware atualizado.');
  } finally {
    clearTimeout(timeout);
    reader.releaseLock();
    await port.close();
  }
}
