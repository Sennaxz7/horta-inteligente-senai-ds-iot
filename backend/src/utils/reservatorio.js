// Padrão do protótipo. O limite ainda precisa ser validado com o sensor físico.
const LIMITE_RESERVATORIO_BAIXO = 3210;
const JANELA_NIVEL_AGUA = 5;

function resumirNivelAgua(leituras) {
  let amostras = [];
  // Leituras em ordem cronológica. Uma falha reinicia a janela.
  for (const leitura of leituras.slice(-JANELA_NIVEL_AGUA)) {
    if (!Number.isInteger(leitura) || leitura < 0 || leitura > 4095) amostras = [];
    else amostras.push(leitura);
  }
  const ordenadas = [...amostras].sort((a, b) => a - b);
  const meio = Math.floor(ordenadas.length / 2);
  const mediana = !ordenadas.length ? null : ordenadas.length % 2
    ? ordenadas[meio] : (ordenadas[meio - 1] + ordenadas[meio]) / 2;
  return {
    nivelAguaMediana: mediana,
    amostrasNivelAgua: amostras.length,
    estadoReservatorio: mediana === null ? "SEM_LEITURA"
      : mediana <= LIMITE_RESERVATORIO_BAIXO ? "BAIXO" : "NORMAL",
    nivelAguaPercentual: null,
    nivelAguaValido: mediana !== null,
  };
}

// Compatibilidade com históricos e dispositivos ultrassônicos anteriores.
function calcularNivelAgua(calibracao, dados) {
  if (!calibracao) return null;
  const analogico = calibracao.tipo === "NIVEL_ANALOGICO";
  const leitura = analogico ? dados.nivelAguaBruto : dados.distanciaAguaCm;
  const vazio = analogico ? calibracao.leituraVazio : calibracao.distanciaVazioCm;
  const cheio = analogico ? calibracao.leituraCheio : calibracao.distanciaCheioCm;
  if (!Number.isFinite(leitura) || !Number.isFinite(vazio) || !Number.isFinite(cheio) || vazio === cheio) return null;
  const percentual = (leitura - vazio) / (cheio - vazio) * 100;
  if (percentual < 0 || percentual > 100) return null;
  return Math.round(percentual * 100) / 100;
}

module.exports = { calcularNivelAgua, resumirNivelAgua, LIMITE_RESERVATORIO_BAIXO, JANELA_NIVEL_AGUA };
